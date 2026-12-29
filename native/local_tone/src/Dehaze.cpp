#include "local_tone/Dehaze.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "dhz_air.h"
#include "dhz_airfin.h"
#include "dhz_apply.h"
#include "dhz_boxmm.h"
#include "dhz_down.h"
#include "dhz_gf_ab.h"
#include "dhz_gf_mean.h"
#include "dhz_hist.h"
#include "dhz_scan.h"
#include "rawr/vk/DeviceObjects.h"

namespace rawr::local_tone {
namespace {

// Mirrors DhzPush in dhz_common.glsl.
struct Push {
    std::uint32_t w, h, lw, lh;
    std::uint32_t factor, radius, mode, srcOff;
    std::uint32_t dstOff, pass, shift, bits;
    float invExposure, strength, distance, eps;
};
static_assert(sizeof(Push) == 64, "dehaze push layout");

// Mirrors DhzState.
struct State {
    std::uint32_t prefix, rank, total, pad;
    float crit, critB, distanceMax, tmin;
    float A[4];
};
static_assert(sizeof(State) == 48, "dehaze state layout");

constexpr std::uint32_t kBindings = 8;  // 0-4, 6 buffers; 5 image, 7 second target (apply)
constexpr bool isImageBinding(std::uint32_t b) { return b == 5 || b == 7; }
constexpr std::uint32_t kChunk = 8192;  // DHZ_CHUNK
constexpr std::uint32_t kGfStrip = 32;  // dhz_gf_*.comp STRIP
constexpr std::uint32_t kSrcF = 0, kSrcDark = 1, kSrcM = 2, kMax = 4, kCols = 8;

void check(VkResult result, const char* what) {
    if (result != VK_SUCCESS)
        throw std::runtime_error(std::string("dehaze: ") + what + " (" + std::to_string(result) + ")");
}

// darktable's adaptive radii (hazeremoval.c params v3), wscale against a 4000 px long edge (ours).
void windows(std::uint32_t lw, std::uint32_t lh, std::uint32_t& w1, std::uint32_t& w2) {
    const float s = float(std::min(1.0, std::max(lw, lh) / 4000.0));
    w1 = 2u + std::uint32_t(std::ceil(4.0f * s));
    w2 = 3u + std::uint32_t(std::ceil(6.0f * s));
}

}  // namespace

struct DehazeProcessor::Impl {
    rawr::vk::GpuContext gpu;
    rawr::vk::DeviceObjects objects;
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline down = VK_NULL_HANDLE, boxmm = VK_NULL_HANDLE, hist = VK_NULL_HANDLE, scan = VK_NULL_HANDLE,
               air = VK_NULL_HANDLE, airfin = VK_NULL_HANDLE, gfAb = VK_NULL_HANDLE, gfMean = VK_NULL_HANDLE,
               apply = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memory{};

    struct Buffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        void* mapped = nullptr;
    };
    struct Slot {
        rawr::vk::DeviceObjects owned, retired;  // retired: replaced, another slot's frame may still read it
        std::uint32_t w = 0, h = 0, factor = 0, lw = 0, lh = 0, w1 = 0, w2 = 0;
        Buffer v, f, hist, state, partial, dummy;
        VkDescriptorSet set = VK_NULL_HANDLE, applySet = VK_NULL_HANDLE;  // estimate / standalone recovery
        DehazeParams params;
        bool estimated = false;
        std::uint64_t bytes = 0;
    };
    std::vector<Slot> slots;

    Impl(const rawr::vk::GpuContext& context, std::uint32_t slotCount) : gpu(context), objects(context.device) {
        if (!gpu.device || !gpu.physicalDevice) throw std::invalid_argument("dehaze: missing device");
        vkGetPhysicalDeviceMemoryProperties(gpu.physicalDevice, &memory);
        slotCount = std::clamp<std::uint32_t>(slotCount, 1u, kMaxSlots);
        std::vector<VkDescriptorSetLayoutBinding> bindings;
        for (std::uint32_t b = 0; b < kBindings; ++b) {
            VkDescriptorSetLayoutBinding binding{};
            binding.binding = b;
            binding.descriptorType = isImageBinding(b) ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            binding.descriptorCount = 1;
            binding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
            bindings.push_back(binding);
        }
        VkDescriptorSetLayoutCreateInfo lci{};
        lci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        lci.bindingCount = kBindings;
        lci.pBindings = bindings.data();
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
        down = pipeline(dhz_down_spv, dhz_down_spv_size);
        boxmm = pipeline(dhz_boxmm_spv, dhz_boxmm_spv_size);
        hist = pipeline(dhz_hist_spv, dhz_hist_spv_size);
        scan = pipeline(dhz_scan_spv, dhz_scan_spv_size);
        air = pipeline(dhz_air_spv, dhz_air_spv_size);
        airfin = pipeline(dhz_airfin_spv, dhz_airfin_spv_size);
        gfAb = pipeline(dhz_gf_ab_spv, dhz_gf_ab_spv_size);
        gfMean = pipeline(dhz_gf_mean_spv, dhz_gf_mean_spv_size);
        apply = pipeline(dhz_apply_spv, dhz_apply_spv_size);
        const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 * slotCount * (kBindings - 2)},
                                              {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2 * slotCount * 2}};
        VkDescriptorPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        poolInfo.maxSets = 2 * slotCount;
        poolInfo.poolSizeCount = 2;
        poolInfo.pPoolSizes = sizes;
        check(vkCreateDescriptorPool(gpu.device, &poolInfo, nullptr, &pool), "descriptor pool");
        objects.adoptDescriptorPool(pool);
        slots.resize(slotCount);
        for (auto& slot : slots) {
            const VkDescriptorSetLayout layouts[2] = {setLayout, setLayout};
            VkDescriptorSet sets[2] = {};
            VkDescriptorSetAllocateInfo ai{};
            ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
            ai.descriptorPool = pool;
            ai.descriptorSetCount = 2;
            ai.pSetLayouts = layouts;
            check(vkAllocateDescriptorSets(gpu.device, &ai, sets), "descriptor set");
            slot.set = sets[0];
            slot.applySet = sets[1];
        }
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

    Buffer buffer(rawr::vk::DeviceObjects& owner, VkDeviceSize size, bool host, std::uint64_t& bytes) {
        Buffer out{};
        VkBufferCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        ci.size = std::max<VkDeviceSize>(size, 16);
        ci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        check(vkCreateBuffer(gpu.device, &ci, nullptr, &out.buffer), "buffer");
        owner.adoptBuffer(out.buffer);
        VkMemoryRequirements mr{};
        vkGetBufferMemoryRequirements(gpu.device, out.buffer, &mr);
        const VkMemoryPropertyFlags want = host ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                                : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        std::uint32_t type = UINT32_MAX;
        for (std::uint32_t i = 0; i < memory.memoryTypeCount && type == UINT32_MAX; ++i)
            if ((mr.memoryTypeBits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & want) == want) type = i;
        if (type == UINT32_MAX) throw std::runtime_error("dehaze: no memory type");
        VkMemoryAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        ai.allocationSize = mr.size;
        ai.memoryTypeIndex = type;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        check(vkAllocateMemory(gpu.device, &ai, nullptr, &mem), "buffer memory");
        owner.adoptMemory(mem);
        check(vkBindBufferMemory(gpu.device, out.buffer, mem, 0), "bind buffer");
        if (host) check(vkMapMemory(gpu.device, mem, 0, VK_WHOLE_SIZE, 0, &out.mapped), "map");
        bytes += mr.size;
        return out;
    }

    void ensure(Slot& slot, std::uint32_t w, std::uint32_t h, std::uint32_t factor) {
        if (slot.w == w && slot.h == h && slot.factor == factor) return;
        rawr::vk::DeviceObjects fresh(gpu.device);
        std::uint64_t bytes = 0;
        const std::uint32_t lw = std::max(1u, w / factor), lh = std::max(1u, h / factor);
        const std::uint64_t n = std::uint64_t(lw) * lh, groups = (n + kChunk - 1) / kChunk;
        slot.v = buffer(fresh, 2 * n * 16, false, bytes);
        slot.f = buffer(fresh, 3 * n * 4, false, bytes);
        slot.hist = buffer(fresh, 2048 * 4, false, bytes);
        slot.state = buffer(fresh, sizeof(State), true, bytes);
        slot.partial = buffer(fresh, groups * 16, false, bytes);
        slot.dummy = buffer(fresh, 16, false, bytes);
        slot.retired = std::move(slot.owned);
        slot.owned = std::move(fresh);
        slot.w = w;
        slot.h = h;
        slot.factor = factor;
        slot.lw = lw;
        slot.lh = lh;
        windows(lw, lh, slot.w1, slot.w2);
        slot.estimated = false;
        slot.bytes = bytes;
    }

    // second: binding 7 (standalone recovery's second target); otherwise `image` again.
    void writeSet(const Slot& slot, VkDescriptorSet set, VkImageView image, VkImageView second, VkBuffer debug) {
        VkDescriptorBufferInfo infos[kBindings]{};
        const VkDescriptorImageInfo imageInfos[2] = {{VK_NULL_HANDLE, image, VK_IMAGE_LAYOUT_GENERAL},
                                                     {VK_NULL_HANDLE, second ? second : image, VK_IMAGE_LAYOUT_GENERAL}};
        VkWriteDescriptorSet writes[kBindings]{};
        const VkBuffer buffers[kBindings] = {slot.v.buffer,       slot.f.buffer,  slot.hist.buffer,
                                             slot.state.buffer,   slot.partial.buffer, VK_NULL_HANDLE,
                                             debug ? debug : slot.dummy.buffer, VK_NULL_HANDLE};
        for (std::uint32_t b = 0; b < kBindings; ++b) {
            writes[b].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[b].dstSet = set;
            writes[b].dstBinding = b;
            writes[b].descriptorCount = 1;
            if (isImageBinding(b)) {
                writes[b].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
                writes[b].pImageInfo = &imageInfos[b == 5 ? 0 : 1];
            } else {
                infos[b] = {buffers[b], 0, VK_WHOLE_SIZE};
                writes[b].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                writes[b].pBufferInfo = &infos[b];
            }
        }
        vkUpdateDescriptorSets(gpu.device, kBindings, writes, 0, nullptr);
    }
};

DehazeProcessor::DehazeProcessor(const rawr::vk::GpuContext& gpu, std::uint32_t slots)
    : impl_(std::make_unique<Impl>(gpu, slots)) {}
DehazeProcessor::~DehazeProcessor() = default;

std::uint64_t DehazeProcessor::deviceBytes(std::uint32_t slot) const {
    return impl_->slots[std::min<std::size_t>(slot, impl_->slots.size() - 1)].bytes;
}

void DehazeProcessor::releaseScratch() {
    for (auto& slot : impl_->slots) {
        slot.owned.reset();
        slot.retired.reset();
        slot.v = slot.f = slot.hist = slot.state = slot.partial = slot.dummy = {};
        slot.w = slot.h = slot.factor = slot.lw = slot.lh = 0;
        slot.estimated = false;
        slot.bytes = 0;
    }
}

bool DehazeProcessor::recordEstimate(VkCommandBuffer cmd, std::uint32_t width, std::uint32_t height,
                                     const ImageRef& image, const DehazeParams& params, std::uint32_t slotIndex,
                                     const LlfPhaseHook& hook) {
    if (!dehazeActive(params) || !cmd || !image.view || params.factor < 1 || params.factor > 16 ||
        width < params.factor || height < params.factor || !std::isfinite(params.strength + params.distance))
        return false;
    auto& d = *impl_;
    auto& slot = d.slots[std::min<std::size_t>(slotIndex, d.slots.size() - 1)];
    slot.retired.reset();
    d.ensure(slot, width, height, params.factor);
    d.writeSet(slot, slot.set, image.view, VK_NULL_HANDLE, VK_NULL_HANDLE);
    slot.params = params;
    const std::uint32_t lw = slot.lw, lh = slot.lh, n = lw * lh, groups = (n + kChunk - 1) / kChunk;
    Push p{};
    p.w = width;
    p.h = height;
    p.lw = lw;
    p.lh = lh;
    p.factor = params.factor;
    p.invExposure = 1.0f / params.exposure;
    p.strength = params.strength;
    p.distance = std::clamp(params.distance, 0.0f, 1.0f);
    const float sqrtEps = std::sqrt(0.025f);
    p.eps = sqrtEps * sqrtEps;  // guided_filter.c squares sqrt_eps

    const auto barrier = [&](VkPipelineStageFlags src = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VkAccessFlags srcAccess = VK_ACCESS_SHADER_WRITE_BIT) {
        VkMemoryBarrier b{};
        b.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        b.srcAccessMask = srcAccess;
        b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, src, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
    };
    const auto dispatch = [&](VkPipeline pipe, std::uint32_t gx, std::uint32_t gy) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, d.layout, 0, 1, &slot.set, 0, nullptr);
        vkCmdPushConstants(cmd, d.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(p), &p);
        vkCmdDispatch(cmd, gx, gy, 1);
        barrier();
    };
    const auto box = [&](std::uint32_t mode, std::uint32_t radius, std::uint32_t src, std::uint32_t dst) {
        p.mode = mode;
        p.radius = radius;
        p.srcOff = src;
        p.dstOff = dst;
        dispatch(d.boxmm, (lw + 15) / 16, (lh + 7) / 8);
    };
    const auto phase = [&](const char* name) {
        if (hook) cmd = hook(cmd, name);
    };

    vkCmdFillBuffer(cmd, slot.hist.buffer, 0, VK_WHOLE_SIZE, 0);
    barrier(VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    dispatch(d.down, (lw + 7) / 8, (lh + 7) / 8);  // dhz_down.comp OUT
    phase("dhz_down");
    // Dark channel: box min of min(r, g, b), rows into scratch X, columns into F[0, n).
    box(kSrcDark, slot.w1, 0, n);
    box(kSrcF | kCols, slot.w1, n, 0);
    // Airlight: exact 95% quantiles by radix select (11 + 11 + 10 bits), then the mean.
    static constexpr std::uint32_t shifts[3] = {21, 10, 0}, bits[3] = {11, 11, 10};
    for (std::uint32_t q = 0; q < 2; ++q)
        for (std::uint32_t pass = 0; pass < 3; ++pass) {
            p.mode = q;
            p.pass = pass;
            p.shift = shifts[pass];
            p.bits = bits[pass];
            dispatch(d.hist, groups, 1);
            dispatch(d.scan, 1, 1);
        }
    dispatch(d.air, groups, 1);
    p.mode = groups;
    dispatch(d.airfin, 1, 1);
    phase("dhz_air");
    // m = min_c(I_c / A_c), box min then box max (radius w1) -> F[2n, 3n).
    box(kSrcM, slot.w1, 0, n);
    box(kSrcF | kCols, slot.w1, n, 2 * n);
    box(kSrcF | kMax, slot.w1, 2 * n, n);
    box(kSrcF | kMax | kCols, slot.w1, n, 2 * n);
    phase("dhz_m");
    // Guided filter coefficients (radius w2) and their box mean.
    p.radius = slot.w2;
    p.srcOff = 2 * n;
    dispatch(d.gfAb, (lw + 63) / 64, (lh + kGfStrip - 1) / kGfStrip);
    phase("dhz_ab");
    dispatch(d.gfMean, (lw + 63) / 64, (lh + kGfStrip - 1) / kGfStrip);
    phase("dhz_gf");
    slot.estimated = true;
    return true;
}

DehazeView DehazeProcessor::view(std::uint32_t slotIndex) const {
    const auto& slot = impl_->slots[std::min<std::size_t>(slotIndex, impl_->slots.size() - 1)];
    DehazeView v{};
    if (!slot.estimated) return v;
    v.coefficients = slot.v.buffer;
    v.state = slot.state.buffer;
    v.smallWidth = slot.lw;
    v.smallHeight = slot.lh;
    v.strength = slot.params.strength;
    v.invExposure = 1.0f / slot.params.exposure;
    return v;
}

bool DehazeProcessor::recordApply(VkCommandBuffer cmd, const ImageRef& target, std::uint32_t slotIndex,
                                  VkBuffer debugTransmission, const ImageRef& secondTarget,
                                  std::uint32_t estimateSlot) {
    auto& d = *impl_;
    const VkDescriptorSet set = d.slots[std::min<std::size_t>(slotIndex, d.slots.size() - 1)].applySet;
    const auto& slot = d.slots[std::min<std::size_t>(estimateSlot == kOwnEstimate ? slotIndex : estimateSlot, d.slots.size() - 1)];
    if (!cmd || !target.view || !target.image || !slot.estimated) return false;
    const bool second = secondTarget.view && secondTarget.image;
    if (second && (secondTarget.image == target.image || secondTarget.view == target.view)) return false;
    d.writeSet(slot, set, target.view, second ? secondTarget.view : VK_NULL_HANDLE, debugTransmission);
    Push p{};
    p.w = slot.w;
    p.h = slot.h;
    p.lw = slot.lw;
    p.lh = slot.lh;
    p.mode = (debugTransmission ? 1u : 0u) | (second ? 2u : 0u);
    p.invExposure = 1.0f / slot.params.exposure;
    p.strength = slot.params.strength;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, d.apply);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, d.layout, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(cmd, d.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(p), &p);
    vkCmdDispatch(cmd, (slot.w + 15) / 16, (slot.h + 15) / 16, 1);
    VkImageMemoryBarrier done{};
    done.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    done.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    done.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    done.oldLayout = done.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    done.srcQueueFamilyIndex = done.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    done.image = target.image;
    done.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageMemoryBarrier doneBoth[2] = {done, done};
    doneBoth[1].image = secondTarget.image;
    VkMemoryBarrier mem{};
    mem.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mem.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mem.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mem, 0, nullptr,
                         second ? 2u : 1u, doneBoth);
    return true;
}

DehazeStats DehazeProcessor::readStats(std::uint32_t slotIndex) const {
    const auto& slot = impl_->slots[std::min<std::size_t>(slotIndex, impl_->slots.size() - 1)];
    DehazeStats s{};
    if (!slot.estimated) return s;
    State st{};
    std::memcpy(&st, slot.state.mapped, sizeof(st));
    s.airlight = {st.A[0], st.A[1], st.A[2]};
    s.critHaze = st.crit;
    s.critBright = st.critB;
    s.distanceMax = st.distanceMax;
    s.tmin = st.tmin;
    s.w1 = slot.w1;
    s.w2 = slot.w2;
    s.smallWidth = slot.lw;
    s.smallHeight = slot.lh;
    return s;
}

}  // namespace rawr::local_tone
