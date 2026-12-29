#include "develop/render/DcpRenderStage.h"

#include <dcp.h>
#include <dcp_tex.h>

#include <algorithm>
#include <cstring>
#include <stdexcept>

#ifdef __ANDROID__
#include <android/log.h>
#include <sys/system_properties.h>
#endif

#include "color/ColorMath.h"
#include "color/DcpRenderData.h"
#include "vulkan/HostMemory.h"
namespace rawrcam::develop::rendered {
namespace {
void check(VkResult r) {
    if (r != VK_SUCCESS) throw std::runtime_error("DCP GPU setup failed: " + std::to_string(r));
}
uint32_t memoryType(VkPhysicalDevice physical, uint32_t bits, VkMemoryPropertyFlags flags) {
    VkPhysicalDeviceMemoryProperties properties{};
    vkGetPhysicalDeviceMemoryProperties(physical, &properties);
    for (uint32_t i = 0; i < properties.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (properties.memoryTypes[i].propertyFlags & flags) == flags) return i;
    throw std::runtime_error("DCP GPU setup failed: no memory type");
}
// A buffer of [size] bytes in [flags] memory, owned by [owner].
VkBuffer makeBuffer(VkPhysicalDevice physical, VkDevice device, rawr::vk::DeviceObjects& owner, VkDeviceSize size,
                    VkBufferUsageFlags usage, VkMemoryPropertyFlags flags, VkDeviceMemory* memoryOut = nullptr) {
    VkBufferCreateInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size = size;
    bi.usage = usage;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer buffer;
    check(vkCreateBuffer(device, &bi, nullptr, &buffer));
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device, buffer, &req);
    VkMemoryAllocateInfo mi{};
    mi.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mi.allocationSize = req.size;
    try {
        mi.memoryTypeIndex = memoryType(physical, req.memoryTypeBits, flags);
    } catch (...) {
        vkDestroyBuffer(device, buffer, nullptr);
        throw;
    }
    VkDeviceMemory memory = VK_NULL_HANDLE;
    const auto allocated = vkAllocateMemory(device, &mi, nullptr, &memory);
    if (allocated != VK_SUCCESS) {
        vkDestroyBuffer(device, buffer, nullptr);
        check(allocated);
    }
    // Memory adopted first, so destruction frees the buffer first.
    owner.adoptMemory(memory);
    owner.adoptBuffer(buffer);
    check(vkBindBufferMemory(device, buffer, memory, 0));
    if (memoryOut) *memoryOut = memory;
    return buffer;
}
uint16_t toHalf(float f) {
    uint32_t x;
    std::memcpy(&x, &f, 4);
    const uint32_t sign = (x >> 16) & 0x8000u;
    int32_t exponent = int32_t((x >> 23) & 0xffu) - 127 + 15;
    uint32_t mantissa = x & 0x7fffffu;
    if (((x >> 23) & 0xffu) == 0xffu) return uint16_t(sign | 0x7c00u | (mantissa ? 0x200u : 0u));
    if (exponent >= 31) return uint16_t(sign | 0x7c00u);
    if (exponent <= 0) {
        if (exponent < -10) return uint16_t(sign);
        mantissa |= 0x800000u;
        const uint32_t shift = uint32_t(14 - exponent);
        uint32_t half = mantissa >> shift;
        if ((mantissa >> (shift - 1)) & 1u) ++half;
        return uint16_t(sign | half);
    }
    uint32_t half = sign | (uint32_t(exponent) << 10) | (mantissa >> 13);
    if (mantissa & 0x1000u) ++half;  // round half up; carries into the exponent correctly
    return uint16_t(half);
}
struct Push {
    float toProfile[12];
    float toCamera[12];
    float weight;
};
}  // namespace
DcpRenderStage::DcpRenderStage(VkPhysicalDevice physical, VkDevice device, bool realtime)
    : physical_(physical), device_(device), objects_(device), storage_(device), realtime_(realtime) {
    // Bindings 2..4 (the hue/sat maps and the look table as 3D textures) only for the texture pipeline.
    const VkDescriptorSetLayoutBinding bindings[] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo di{};
    di.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    di.bindingCount = 5;
    di.pBindings = bindings;
    VkDescriptorSetLayout dsl;
    check(vkCreateDescriptorSetLayout(device_, &di, nullptr, &dsl));
    objects_.adoptDescriptorSetLayout(dsl);
    VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo li{};
    li.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    li.setLayoutCount = 1;
    li.pSetLayouts = &dsl;
    li.pushConstantRangeCount = 1;
    li.pPushConstantRanges = &push;
    check(vkCreatePipelineLayout(device_, &li, nullptr, &layout_));
    objects_.adoptPipelineLayout(layout_);
    VkShaderModuleCreateInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    si.codeSize = dcp_spv_size;
    si.pCode = reinterpret_cast<const uint32_t*>(dcp_spv);
    VkShaderModule shader;
    check(vkCreateShaderModule(device_, &si, nullptr, &shader));
    objects_.adoptShaderModule(shader);
    VkComputePipelineCreateInfo pi{};
    pi.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    pi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pi.stage.module = shader;
    pi.stage.pName = "main";
    pi.layout = layout_;
    check(vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &pi, nullptr, &pipeline_));
    objects_.adoptPipeline(pipeline_);
    if (realtime_) {
        VkShaderModuleCreateInfo ti = si;
        ti.codeSize = dcp_tex_spv_size;
        ti.pCode = reinterpret_cast<const uint32_t*>(dcp_tex_spv);
        VkShaderModule textureShader;
        check(vkCreateShaderModule(device_, &ti, nullptr, &textureShader));
        objects_.adoptShaderModule(textureShader);
        VkComputePipelineCreateInfo tp = pi;
        tp.stage.module = textureShader;
        check(vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &tp, nullptr, &texturePipeline_));
        objects_.adoptPipeline(texturePipeline_);
        // Trilinear; sat (x) and value (z) clamp, hue (y) wraps round the circle.
        VkSamplerCreateInfo sc{};
        sc.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        sc.magFilter = VK_FILTER_LINEAR;
        sc.minFilter = VK_FILTER_LINEAR;
        sc.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sc.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sc.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        sc.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sc.maxLod = 0.0f;
        check(vkCreateSampler(device_, &sc, nullptr, &sampler_));
        objects_.adoptSampler(sampler_);
    }
    VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2},
                                    {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 6}};
    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets = 2;
    poolInfo.poolSizeCount = 3;
    poolInfo.pPoolSizes = sizes;
    VkDescriptorPool pool;
    check(vkCreateDescriptorPool(device_, &poolInfo, nullptr, &pool));
    objects_.adoptDescriptorPool(pool);
    VkDescriptorSetLayout layouts[] = {dsl, dsl};
    VkDescriptorSetAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool = pool;
    ai.descriptorSetCount = 2;
    ai.pSetLayouts = layouts;
    check(vkAllocateDescriptorSets(device_, &ai, sets_.data()));
}
void DcpRenderStage::record(VkCommandBuffer command, const color::DcpProfilePtr& profile,
                            const std::array<float, 9>& cameraToSrgb, float weight1, uint32_t width, uint32_t height,
                            VkImageView first, VkImageView second, bool toneCurve) {
    if (!profile || !first) return;
    if (profile->hueSatMap1.empty() && profile->lookTable.empty() && (!toneCurve || profile->toneCurve.empty()) &&
        profile->baselineExposureOffset.value_or(0) == 0)
        return;
    using namespace color::math;
    // DCP tables are defined in linear ProPhoto RGB (D50).
    constexpr Matrix3 proPhotoToD50{.7976749f, .1351917f, .0313534f, .2880402f, .7118741f, .0000857f, 0, 0, .82521f};
    const auto proPhotoToSrgb = multiply(kXyzD65ToLinearSrgb, multiply(kD50ToD65Bradford, proPhotoToD50));
    const auto srgbToProfile = inverse(proPhotoToSrgb);
    const auto toProfile = multiply(*srgbToProfile, cameraToSrgb);
    const auto toCamera = inverse(toProfile);
    if (!toCamera) {
        if (singularProfile_.get() != profile.get() || singularMatrix_ != toProfile) {
            singularProfile_ = profile;
            singularMatrix_ = toProfile;
#ifdef __ANDROID__
            __android_log_print(ANDROID_LOG_WARN, "RawrCamNative", "DCP_RENDER_SKIPPED reason=singular_matrix profile=%s",
                                profile->name.c_str());
#endif
        }
        return;
    }
    readMode();
    // The tables are filled by a copy in this command buffer. Photos redo it every time (it is small): after a
    // render that failed before submitting, a kept table would be empty and colour the next photo wrong.
    if (!realtime_ || profile_ != profile || toneCurve_ != toneCurve || uploadedMode_ != mode_)
        upload(command, profile, toneCurve);
    Push push{};
    for (size_t row = 0; row < 3; ++row)
        for (size_t col = 0; col < 3; ++col) {
            push.toProfile[row * 4 + col] = toProfile[row * 3 + col];
            push.toCamera[row * 4 + col] = (*toCamera)[row * 3 + col];
        }
    push.weight = std::clamp(weight1, 0.0f, 1.0f);
    VkMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1,
                         &barrier, 0, nullptr, 0, nullptr);
    const VkImageView views[] = {first, second};
    for (size_t i = 0; i < 2; ++i) {
        if (!views[i] || (i == 1 && second == first)) continue;
        const bool textured = mode_ == 2 && texturePipeline_ != VK_NULL_HANDLE;
        VkDescriptorImageInfo image{VK_NULL_HANDLE, views[i], VK_IMAGE_LAYOUT_GENERAL};
        VkDescriptorBufferInfo buffer{buffer_, 0, VK_WHOLE_SIZE};
        VkDescriptorImageInfo maps[3]{};
        VkWriteDescriptorSet writes[5]{};
        for (auto& w : writes) {
            w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w.dstSet = sets_[i];
            w.descriptorCount = 1;
        }
        writes[0].dstBinding = 0;
        writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        writes[0].pImageInfo = &image;
        writes[1].dstBinding = 1;
        writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[1].pBufferInfo = &buffer;
        for (uint32_t m = 0; m < 3; ++m) {
            maps[m] = {sampler_, maps_[m], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            writes[2 + m].dstBinding = 2 + m;
            writes[2 + m].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[2 + m].pImageInfo = &maps[m];
        }
        vkUpdateDescriptorSets(device_, textured ? 5u : 2u, writes, 0, nullptr);
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, textured ? texturePipeline_ : pipeline_);
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &sets_[i], 0, nullptr);
        vkCmdPushConstants(command, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(command, (width + 15) / 16, (height + 15) / 16, 1);
    }
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0,
                         nullptr, 0, nullptr);
}
void DcpRenderStage::readMode() {
    if (!realtime_) {
        mode_ = 1;
        return;
    }
    // Read now and then (every ~4 s of viewfinder frames), so adb can switch it while the camera runs.
    if (records_++ % 120u != 0u) return;
    int mode = 2;
#ifdef __ANDROID__
    char value[PROP_VALUE_MAX] = {};
    if (__system_property_get("debug.rawr.dcp_vf", value) > 0 && value[0] >= '0' && value[0] <= '2') mode = value[0] - '0';
#endif
    if (mode == 2 && texturePipeline_ == VK_NULL_HANDLE) mode = 1;
    if (mode != mode_) {
        mode_ = mode;
#ifdef __ANDROID__
        __android_log_print(ANDROID_LOG_INFO, "RawrCamNative", "DCP_STAGE_MODE dcp_vf=%d (0 host, 1 device, 2 textures)", mode_);
#endif
    }
}

void DcpRenderStage::upload(VkCommandBuffer command, const color::DcpProfilePtr& profile, bool toneCurve) {
    const auto data = color::dcpRenderData(*profile, toneCurve);
    rawr::vk::DeviceObjects storage(device_);
    const VkDeviceSize bytes = data.size() * sizeof(float);
    VkBuffer buffer;
    if (mode_ == 0) {
        // As before: the GPU reads the tables from host memory.
        VkDeviceMemory memory = VK_NULL_HANDLE;
        buffer = makeBuffer(physical_, device_, storage, bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &memory);
        void* mapped = nullptr;
        check(vkMapMemory(device_, memory, 0, bytes, 0, &mapped));
        std::memcpy(mapped, data.data(), bytes);
        vkUnmapMemory(device_, memory);
    } else {
        // The GPU's own memory, filled by a copy recorded ahead of the dispatches (the staging buffer lives as long
        // as the tables: this frame's command buffer reads it).
        buffer = makeBuffer(physical_, device_, storage, bytes,
                            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VkDeviceMemory stagingMemory = VK_NULL_HANDLE;
        VkBuffer staging = makeBuffer(physical_, device_, storage, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                      &stagingMemory);
        void* mapped = nullptr;
        check(vkMapMemory(device_, stagingMemory, 0, bytes, 0, &mapped));
        std::memcpy(mapped, data.data(), bytes);
        vkUnmapMemory(device_, stagingMemory);
        VkBufferCopy region{0, 0, bytes};
        vkCmdCopyBuffer(command, staging, buffer, 1, &region);
    }
    maps_ = {};
    if (mode_ == 2) {
        // The three tables (hue/sat map 1 and 2, look table) as RGBA16F 3D images: x = sat (fastest in the data),
        // y = hue, z = value. An empty table gets a 1x1x1 image the shader never samples.
        const color::DcpHueSatTable* tables[] = {&profile->hueSatMap1, &profile->hueSatMap2, &profile->lookTable};
        for (uint32_t t = 0; t < 3; ++t) {
            const auto& table = *tables[t];
            const uint32_t w = table.empty() ? 1u : uint32_t(table.sats), h = table.empty() ? 1u : uint32_t(table.hues),
                           d = table.empty() ? 1u : uint32_t(table.vals);
            std::vector<uint16_t> texels(size_t(w) * h * d * 4, 0);
            if (!table.empty())
                for (size_t i = 0; i < size_t(w) * h * d; ++i) {
                    texels[i * 4] = toHalf(table.data[i * 3]);
                    texels[i * 4 + 1] = toHalf(table.data[i * 3 + 1]);
                    texels[i * 4 + 2] = toHalf(table.data[i * 3 + 2]);
                }
            VkImageCreateInfo ic{};
            ic.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
            ic.imageType = VK_IMAGE_TYPE_3D;
            ic.format = VK_FORMAT_R16G16B16A16_SFLOAT;
            ic.extent = {w, h, d};
            ic.mipLevels = 1;
            ic.arrayLayers = 1;
            ic.samples = VK_SAMPLE_COUNT_1_BIT;
            ic.tiling = VK_IMAGE_TILING_OPTIMAL;
            ic.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            ic.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            ic.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            VkImage image;
            check(vkCreateImage(device_, &ic, nullptr, &image));
            VkMemoryRequirements req{};
            vkGetImageMemoryRequirements(device_, image, &req);
            VkMemoryAllocateInfo mi{};
            mi.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            mi.allocationSize = req.size;
            VkDeviceMemory memory = VK_NULL_HANDLE;
            try {
                mi.memoryTypeIndex = memoryType(physical_, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
                check(vkAllocateMemory(device_, &mi, nullptr, &memory));
            } catch (...) {
                vkDestroyImage(device_, image, nullptr);
                throw;
            }
            storage.adoptMemory(memory);
            storage.adoptImage(image);
            check(vkBindImageMemory(device_, image, memory, 0));
            VkImageViewCreateInfo vc{};
            vc.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            vc.image = image;
            vc.viewType = VK_IMAGE_VIEW_TYPE_3D;
            vc.format = ic.format;
            vc.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            VkImageView view;
            check(vkCreateImageView(device_, &vc, nullptr, &view));
            storage.adoptView(view);
            maps_[t] = view;
            const VkDeviceSize texBytes = texels.size() * sizeof(uint16_t);
            VkDeviceMemory stagingMemory = VK_NULL_HANDLE;
            VkBuffer staging = makeBuffer(physical_, device_, storage, texBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                          &stagingMemory);
            void* mapped = nullptr;
            check(vkMapMemory(device_, stagingMemory, 0, texBytes, 0, &mapped));
            std::memcpy(mapped, texels.data(), texBytes);
            vkUnmapMemory(device_, stagingMemory);
            VkImageMemoryBarrier toDst{};
            toDst.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            toDst.srcAccessMask = 0;
            toDst.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            toDst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            toDst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            toDst.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            toDst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            toDst.image = image;
            toDst.subresourceRange = vc.subresourceRange;
            vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr,
                                 0, nullptr, 1, &toDst);
            VkBufferImageCopy copy{};
            copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            copy.imageExtent = {w, h, d};
            vkCmdCopyBufferToImage(command, staging, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
            VkImageMemoryBarrier toRead = toDst;
            toRead.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            toRead.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            toRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            toRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0,
                                 nullptr, 0, nullptr, 1, &toRead);
        }
    }
    if (mode_ != 0) {
        VkMemoryBarrier copied{};
        copied.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        copied.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        copied.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &copied,
                             0, nullptr, 0, nullptr);
    }
    storage_ = std::move(storage);
    buffer_ = buffer;
    profile_ = profile;
    toneCurve_ = toneCurve;
    uploadedMode_ = mode_;
}
}  // namespace rawrcam::develop::rendered
