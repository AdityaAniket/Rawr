#include "capture_sharpening/FineDetail.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#include "fd_luma.h"
#include "fd_main.h"
#include "rawr/vk/DeviceObjects.h"
#include "rawr/vk/OwnedImage.h"

namespace rawr::capsharp {
namespace {

// Mirrors FdPush in fd_common.glsl.
struct Push {
    std::int32_t size[2];
    std::int32_t core[2];
    std::int32_t ctx[2];
    std::uint32_t plane;
    std::uint32_t noiseIndex;
    float lumaWeights[4];
    float strength;
    float pad[3];
};
static_assert(sizeof(Push) == 64, "fine detail push layout");

constexpr std::uint32_t kApron = 7;  // fd_main: 3 px band blurs + 4 px energy blur
constexpr std::uint32_t kTile = 16;
constexpr std::uint64_t kDefaultStripPixels = 16ull << 20;
constexpr std::uint32_t kGridCells = 64;  // shading grid cells along the long image side
constexpr VkDeviceSize kShadingBytes = 16 + (kGridCells + 1) * (kGridCells + 1) * sizeof(float);

// Green gain (mean of the two greens) of a Camera2 shading map at a full-resolution image position; the sampling of
// raw_denoise ChromaShading::greenGainAt, so both stages see the same gain.
float greenGainAt(const FineDetailShading& sh, float x, float y, std::uint32_t imageWidth, std::uint32_t imageHeight) {
    const float sw = float(sh.sensorWidth ? sh.sensorWidth : imageWidth);
    const float shh = float(sh.sensorHeight ? sh.sensorHeight : imageHeight);
    const float scale = float(std::max(sh.sensorScale, 1u));
    const float gx = std::clamp((float(sh.cropX) + x * scale) / std::max(sw - 1.0f, 1.0f), 0.0f, 1.0f) * float(sh.width - 1);
    const float gy = std::clamp((float(sh.cropY) + y * scale) / std::max(shh - 1.0f, 1.0f), 0.0f, 1.0f) * float(sh.height - 1);
    const std::uint32_t x0 = std::uint32_t(gx), y0 = std::uint32_t(gy);
    const std::uint32_t x1 = std::min(x0 + 1, sh.width - 1), y1 = std::min(y0 + 1, sh.height - 1);
    const float fx = gx - float(x0), fy = gy - float(y0);
    const auto g = [&](std::uint32_t cx, std::uint32_t cy) {
        const float* v = sh.gains + (std::size_t(cy) * sh.width + cx) * 4;
        return 0.5f * (v[1] + v[2]);
    };
    const float top = g(x0, y0) + (g(x1, y0) - g(x0, y0)) * fx, bottom = g(x0, y1) + (g(x1, y1) - g(x0, y1)) * fx;
    return std::max(top + (bottom - top) * fy, 1e-3f);
}

struct Strip {
    std::uint32_t coreTop, coreEnd, ctxTop, ctxEnd;
};

void check(VkResult result, const char* what) {
    if (result != VK_SUCCESS)
        throw std::runtime_error(std::string("fine_detail: ") + what + " (" + std::to_string(result) + ")");
}

std::uint32_t memoryType(VkPhysicalDevice physical, std::uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties props{};
    vkGetPhysicalDeviceMemoryProperties(physical, &props);
    for (std::uint32_t i = 0; i < props.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (props.memoryTypes[i].propertyFlags & want) == want) return i;
    throw std::runtime_error("fine_detail: no memory type");
}

void computeBarrier(VkCommandBuffer cmd) {
    VkMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &b, 0,
                         nullptr, 0, nullptr);
}

// Core rows per strip so that core + 2 apron rows fit the budget; one strip when the image fits.
std::vector<Strip> planStrips(std::uint32_t W, std::uint32_t H, std::uint64_t budget) {
    std::vector<Strip> strips;
    if (std::uint64_t(W) * H <= budget) {
        strips.push_back({0, H, 0, H});
        return strips;
    }
    const std::uint64_t rowsFit = budget / W;
    std::uint32_t core = rowsFit > 2 * kApron + 64 ? std::uint32_t(rowsFit - 2 * kApron) : 64u;
    core = std::max(kTile, core / kTile * kTile);
    for (std::uint32_t top = 0; top < H; top += core) {
        const std::uint32_t end = std::min(H, top + core);
        strips.push_back({top, end, top > kApron ? top - kApron : 0u, std::min(H, end + kApron)});
    }
    return strips;
}

}  // namespace

struct FineDetail::Impl {
    rawr::vk::GpuContext gpu;
    rawr::vk::DeviceObjects objects;
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline luma = VK_NULL_HANDLE, main = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkBuffer noiseBuffer = VK_NULL_HANDLE;  // the model passed as floats, written in the command buffer
    VkBuffer shadingBuffer = VK_NULL_HANDLE;  // image-aligned green shading grid (fd_common.glsl ShadingGrid)
    std::vector<float> shadingUpload;

    rawr::vk::DeviceObjects scratch;
    std::uint32_t width = 0, planeRows = 0, planes = 0;
    rawr::vk::OwnedImage plane[2]{};
    bool scratchInitialized = false;
    std::uint64_t bytes = 0;
    std::uint32_t lastStrips = 0;

    explicit Impl(const rawr::vk::GpuContext& context) : gpu(context), objects(context.device), scratch(context.device) {
        if (!gpu.device || !gpu.physicalDevice) throw std::invalid_argument("fine_detail: missing device");
        VkDescriptorSetLayoutBinding bindings[4]{};
        const VkDescriptorType types[4] = {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                           VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
        for (std::uint32_t b = 0; b < 4; ++b) {
            bindings[b].binding = b;
            bindings[b].descriptorType = types[b];
            bindings[b].descriptorCount = b == 1 ? 2 : 1;
            bindings[b].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        }
        VkDescriptorSetLayoutCreateInfo lci{};
        lci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        lci.bindingCount = 4;
        lci.pBindings = bindings;
        check(vkCreateDescriptorSetLayout(gpu.device, &lci, nullptr, &setLayout), "set layout");
        objects.adoptDescriptorSetLayout(setLayout);
        VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
        VkPipelineLayoutCreateInfo pci{};
        pci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pci.setLayoutCount = 1;
        pci.pSetLayouts = &setLayout;
        pci.pushConstantRangeCount = 1;
        pci.pPushConstantRanges = &range;
        check(vkCreatePipelineLayout(gpu.device, &pci, nullptr, &layout), "pipeline layout");
        objects.adoptPipelineLayout(layout);
        luma = pipeline(fd_luma_spv, fd_luma_spv_size);
        main = pipeline(fd_main_spv, fd_main_spv_size);

        const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 3},
                                              {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2}};
        VkDescriptorPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        poolInfo.maxSets = 1;
        poolInfo.poolSizeCount = 2;
        poolInfo.pPoolSizes = sizes;
        check(vkCreateDescriptorPool(gpu.device, &poolInfo, nullptr, &pool), "descriptor pool");
        objects.adoptDescriptorPool(pool);
        VkDescriptorSetAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        ai.descriptorPool = pool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &setLayout;
        check(vkAllocateDescriptorSets(gpu.device, &ai, &set), "descriptor set");
        noiseBuffer = createBuffer(objects, 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        shadingBuffer =
            createBuffer(objects, kShadingBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    }

    VkPipeline pipeline(const unsigned char* code, std::size_t size) {
        VkShaderModuleCreateInfo mi{};
        mi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        mi.codeSize = size;
        mi.pCode = reinterpret_cast<const std::uint32_t*>(code);
        VkShaderModule module = VK_NULL_HANDLE;
        check(vkCreateShaderModule(gpu.device, &mi, nullptr, &module), "shader module");
        objects.adoptShaderModule(module);
        VkComputePipelineCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.module = module;
        ci.stage.pName = "main";
        ci.layout = layout;
        VkPipeline out = VK_NULL_HANDLE;
        check(vkCreateComputePipelines(gpu.device, VK_NULL_HANDLE, 1, &ci, nullptr, &out), "pipeline");
        return objects.adoptPipeline(out);
    }

    VkBuffer createBuffer(rawr::vk::DeviceObjects& owner, VkDeviceSize size, VkBufferUsageFlags usage) {
        VkBufferCreateInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bi.size = size;
        bi.usage = usage;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VkBuffer buffer = VK_NULL_HANDLE;
        check(vkCreateBuffer(gpu.device, &bi, nullptr, &buffer), "buffer");
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(gpu.device, buffer, &req);
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = memoryType(gpu.physicalDevice, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VkDeviceMemory memory = VK_NULL_HANDLE;
        if (vkAllocateMemory(gpu.device, &mai, nullptr, &memory) != VK_SUCCESS) {
            vkDestroyBuffer(gpu.device, buffer, nullptr);
            throw std::runtime_error("fine_detail: buffer memory");
        }
        owner.adoptMemory(memory);
        owner.adoptBuffer(buffer);
        check(vkBindBufferMemory(gpu.device, buffer, memory, 0), "bind buffer");
        return buffer;
    }

    void ensureScratch(std::uint32_t w, std::uint32_t rows, std::uint32_t count) {
        if (w == width && rows == planeRows && count == planes) return;
        scratch.reset();
        rawr::vk::DeviceObjects fresh(gpu.device);
        for (std::uint32_t i = 0; i < count; ++i)
            plane[i] = fresh.adoptOwnedImage(rawr::vk::createOwnedImage(gpu.physicalDevice, gpu.device, w, rows,
                                                                        VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT));
        if (count == 1) plane[1] = plane[0];  // the second descriptor slot must hold a valid view
        scratch = std::move(fresh);
        width = w;
        planeRows = rows;
        planes = count;
        bytes = std::uint64_t(w) * rows * 8u * count;
        scratchInitialized = false;
    }

    bool record(const FineDetailInfo& info) {
        const VkCommandBuffer cmd = info.commandBuffer;
        const float* wb = info.whiteBalance;
        if (!cmd || !info.image || !info.view || info.width < kTile || info.height < kTile) return false;
        if (!(wb[0] > 0.0f && wb[1] > 0.0f && wb[2] > 0.0f) || !std::isfinite(wb[0] + wb[1] + wb[2])) return false;
        if (!(info.strength >= 0.0f && info.strength <= 2.0f)) return false;
        if (!info.noiseModelBuffer && !(std::isfinite(info.noiseA) && std::isfinite(info.noiseB) && info.noiseA >= 0.0f))
            return false;
        const std::uint32_t W = info.width, H = info.height;
        const std::vector<Strip> strips =
            planStrips(W, H, info.maxStripPixels ? info.maxStripPixels : kDefaultStripPixels);
        std::uint32_t rows = 0;
        for (const auto& st : strips) rows = std::max(rows, st.ctxEnd - st.ctxTop);
        ensureScratch((W + 3) / 4, rows, strips.size() > 1 ? 2u : 1u);  // 4 px per texel

        const VkBuffer noise = info.noiseModelBuffer ? info.noiseModelBuffer : noiseBuffer;
        VkDescriptorImageInfo rgbInfo{VK_NULL_HANDLE, info.view, VK_IMAGE_LAYOUT_GENERAL};
        VkDescriptorImageInfo planeInfo[2] = {{VK_NULL_HANDLE, plane[0].view, VK_IMAGE_LAYOUT_GENERAL},
                                              {VK_NULL_HANDLE, plane[1].view, VK_IMAGE_LAYOUT_GENERAL}};
        VkDescriptorBufferInfo noiseInfo{noise, 0, VK_WHOLE_SIZE};
        VkDescriptorBufferInfo shadingInfo{shadingBuffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet writes[4]{};
        for (std::uint32_t b = 0; b < 4; ++b) {
            writes[b].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[b].dstSet = set;
            writes[b].dstBinding = b;
            writes[b].descriptorCount = b == 1 ? 2 : 1;
            writes[b].descriptorType = b >= 2 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        }
        writes[0].pImageInfo = &rgbInfo;
        writes[1].pImageInfo = planeInfo;
        writes[2].pBufferInfo = &noiseInfo;
        writes[3].pBufferInfo = &shadingInfo;
        vkUpdateDescriptorSets(gpu.device, 4, writes, 0, nullptr);

        if (info.timingPool)
            vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, info.timingPool, info.timingQuery);
        if (!scratchInitialized) {
            VkImageMemoryBarrier barriers[2]{};
            for (std::uint32_t i = 0; i < planes; ++i) {
                auto& b = barriers[i];
                b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
                b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
                b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                b.image = plane[i].image;
                b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            }
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0,
                                 nullptr, 0, nullptr, planes, barriers);
            scratchInitialized = true;
        }
        Push push{};
        push.size[0] = std::int32_t(W);
        push.size[1] = std::int32_t(H);
        push.noiseIndex = info.noiseModelBuffer ? info.noiseModelIndex : 0u;
        static constexpr float kRec709[3] = {0.2126f, 0.7152f, 0.0722f};
        for (int c = 0; c < 3; ++c) push.lumaWeights[c] = kRec709[c] * wb[c] / wb[1];
        push.strength = info.strength;
        {
            VkMemoryBarrier before{};  // an earlier record in this command buffer has finished reading both buffers
            before.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            before.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
            before.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &before,
                                 0, nullptr, 0, nullptr);
        }
        {
            // Shading grid: header (gx, gy) then gx * gy gains; gx = 0 turns the gain off.
            std::uint32_t gx = 0, gy = 0;
            const FineDetailShading& sh = info.shading;
            if (sh.valid()) {
                const std::uint32_t longSide = std::max(W, H);
                gx = 1 + std::max(1u, std::uint32_t(std::lround(double(kGridCells) * W / longSide)));
                gy = 1 + std::max(1u, std::uint32_t(std::lround(double(kGridCells) * H / longSide)));
            }
            shadingUpload.assign(4 + std::size_t(gx) * gy, 0.0f);
            std::memcpy(&shadingUpload[0], &gx, 4);
            std::memcpy(&shadingUpload[1], &gy, 4);
            for (std::uint32_t j = 0; j < gy; ++j)
                for (std::uint32_t i = 0; i < gx; ++i)
                    shadingUpload[4 + std::size_t(j) * gx + i] =
                        greenGainAt(sh, float(i) * float(W - 1) / float(gx - 1), float(j) * float(H - 1) / float(gy - 1), W, H);
            vkCmdUpdateBuffer(cmd, shadingBuffer, 0, shadingUpload.size() * sizeof(float), shadingUpload.data());
        }
        {
            if (!info.noiseModelBuffer) {
                const float model[4] = {info.noiseA, info.noiseB, 0.0f, 0.0f};
                vkCmdUpdateBuffer(cmd, noiseBuffer, 0, sizeof model, model);
            }
            VkMemoryBarrier upd{};
            upd.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            upd.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            upd.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &upd,
                                 0, nullptr, 0, nullptr);
        }
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
        const auto dispatch = [&](VkPipeline pipe, const Strip& st, std::uint32_t planeIndex, std::uint32_t rowsOut) {
            Push p = push;
            p.core[0] = std::int32_t(st.coreTop);
            p.core[1] = std::int32_t(st.coreEnd);
            p.ctx[0] = std::int32_t(st.ctxTop);
            p.ctx[1] = std::int32_t(st.ctxEnd);
            p.plane = planeIndex;
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
            vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push), &p);
            vkCmdDispatch(cmd, ((W + 3) / 4 + kTile - 1) / kTile, (rowsOut + kTile - 1) / kTile, 1);  // 16 texels x 16 rows
            computeBarrier(cmd);
        };
        // The luma of strip k + 1 is taken before strip k writes its last rows (the next strip's top apron).
        dispatch(luma, strips[0], 0, strips[0].ctxEnd - strips[0].ctxTop);
        if (info.timingPool)
            vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, info.timingPool, info.timingQuery + 1);
        for (std::size_t k = 0; k < strips.size(); ++k) {
            if (k + 1 < strips.size())
                dispatch(luma, strips[k + 1], std::uint32_t((k + 1) % 2), strips[k + 1].ctxEnd - strips[k + 1].ctxTop);
            dispatch(main, strips[k], std::uint32_t(k % 2), strips[k].coreEnd - strips[k].coreTop);
        }
        if (info.timingPool)
            vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, info.timingPool, info.timingQuery + 2);

        VkMemoryBarrier done{};
        done.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        done.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        done.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT |
                                 VK_PIPELINE_STAGE_HOST_BIT,
                             0, 1, &done, 0, nullptr, 0, nullptr);
        lastStrips = std::uint32_t(strips.size());
        return true;
    }
};

FineDetail::FineDetail(const rawr::vk::GpuContext& gpu) : impl_(std::make_unique<Impl>(gpu)) {}
FineDetail::~FineDetail() = default;
bool FineDetail::record(const FineDetailInfo& info) { return impl_->record(info); }
std::uint64_t FineDetail::scratchBytes() const noexcept { return impl_->bytes; }
std::uint32_t FineDetail::lastStripCount() const noexcept { return impl_->lastStrips; }
void FineDetail::releaseScratch() noexcept {
    impl_->scratch.reset();
    impl_->width = impl_->planeRows = impl_->planes = 0;
    impl_->bytes = 0;
    impl_->scratchInitialized = false;
}

}  // namespace rawr::capsharp
