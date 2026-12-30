#include "RawIntegrityProbe.h"

#include <android/log.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <sstream>
#include <stdexcept>
#include <utility>

#include "raw_integrity_probe.h"

namespace rawrcam::diagnostics {
namespace {
constexpr const char* kTag = "RawrCamNative";
// The shader's layout: a 64x64 window of same-colour samples around the centre, then the bottom 32 rows.
constexpr uint32_t kDense = 64u;
constexpr uint32_t kDenseSamples = kDense * kDense;
constexpr uint32_t kDenseSampleWords = 8u;
constexpr uint32_t kDenseWords = kDenseSamples * kDenseSampleWords;
constexpr uint32_t kBottomW = 32u;
constexpr uint32_t kBottomH = 32u;
constexpr uint32_t kBottomSampleWords = 2u;
constexpr VkDeviceSize kProbeBytes = (kDenseWords + kBottomW * kBottomH * kBottomSampleWords) * sizeof(uint32_t);

void vkCheck(VkResult result, const char* operation) {
    if (result != VK_SUCCESS) throw std::runtime_error(std::string(operation) + " VkResult=" + std::to_string(result));
}
}  // namespace

RawIntegrityProbe::RawIntegrityProbe(Diagnostic diagnostic) : diagnostic_(std::move(diagnostic)) {}
RawIntegrityProbe::~RawIntegrityProbe() { reset(); }

void RawIntegrityProbe::emit(const std::string& line) const {
    if (diagnostic_) diagnostic_(line);
}

uint32_t RawIntegrityProbe::findMemoryType(uint32_t bits, VkMemoryPropertyFlags required, bool* coherent) const {
    VkPhysicalDeviceMemoryProperties properties{};
    vkGetPhysicalDeviceMemoryProperties(physicalDevice_, &properties);
    for (uint32_t i = 0; i < properties.memoryTypeCount; ++i) {
        const auto flags = properties.memoryTypes[i].propertyFlags;
        if ((bits & (1u << i)) && (flags & (required | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
                                      (required | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
            *coherent = true;
            return i;
        }
    }
    for (uint32_t i = 0; i < properties.memoryTypeCount; ++i) {
        if ((bits & (1u << i)) && (properties.memoryTypes[i].propertyFlags & required) == required) {
            *coherent = false;
            return i;
        }
    }
    throw std::runtime_error("No host-visible memory type for RAW integrity probe");
}

void RawIntegrityProbe::initialize(VkPhysicalDevice physicalDevice, VkDevice device, uint32_t rawWidth,
                                   uint32_t rawHeight, uint32_t outputWidth, uint32_t outputHeight) {
    reset();
    physicalDevice_ = physicalDevice;
    device_ = device;
    rawWidth_ = rawWidth;
    rawHeight_ = rawHeight;
    outputWidth_ = outputWidth;
    outputHeight_ = outputHeight;
    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size = kProbeBytes;
    bufferInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    vkCheck(vkCreateBuffer(device_, &bufferInfo, nullptr, &resources_.buffer), "create probe buffer");

    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device_, resources_.buffer, &requirements);
    VkMemoryAllocateInfo allocation{};
    allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex =
        findMemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, &resources_.coherent);
    vkCheck(vkAllocateMemory(device_, &allocation, nullptr, &resources_.memory), "allocate probe memory");
    vkCheck(vkBindBufferMemory(device_, resources_.buffer, resources_.memory, 0), "bind probe buffer");
    vkCheck(vkMapMemory(device_, resources_.memory, 0, VK_WHOLE_SIZE, 0, &resources_.mapped), "map probe buffer");
    std::memset(resources_.mapped, 0, static_cast<size_t>(kProbeBytes));
    resources_.allocationSize = requirements.size;

    std::ostringstream bufferLog;
    bufferLog << "RAW_PROBE_BUFFER bytes=" << static_cast<unsigned long long>(kProbeBytes)
              << " allocation=" << static_cast<unsigned long long>(resources_.allocationSize)
              << " coherent=" << (resources_.coherent ? "yes" : "no");
    __android_log_print(ANDROID_LOG_INFO, kTag, "%s", bufferLog.str().c_str());
    emit(bufferLog.str());

    // Bindings 0-2 are the RAW frame, the linear image and the displayed image; 3 is the output.
    std::array<VkDescriptorSetLayoutBinding, 4> bindings{};
    for (uint32_t i = 0; i < 4; ++i) {
        bindings[i] = {i, i < 3 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                       VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    }
    VkDescriptorSetLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    layoutInfo.bindingCount = static_cast<uint32_t>(bindings.size());
    layoutInfo.pBindings = bindings.data();
    vkCheck(vkCreateDescriptorSetLayout(device_, &layoutInfo, nullptr, &resources_.dsl),
            "create probe descriptor layout");

    const VkPushConstantRange pushRange{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo pipelineLayoutInfo{};
    pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pipelineLayoutInfo.setLayoutCount = 1;
    pipelineLayoutInfo.pSetLayouts = &resources_.dsl;
    pipelineLayoutInfo.pushConstantRangeCount = 1;
    pipelineLayoutInfo.pPushConstantRanges = &pushRange;
    vkCheck(vkCreatePipelineLayout(device_, &pipelineLayoutInfo, nullptr, &resources_.layout),
            "create probe pipeline layout");

    VkShaderModuleCreateInfo shaderInfo{};
    shaderInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    shaderInfo.codeSize = raw_integrity_probe_spv_size;
    shaderInfo.pCode = reinterpret_cast<const uint32_t*>(raw_integrity_probe_spv);
    VkShaderModule shader = VK_NULL_HANDLE;
    vkCheck(vkCreateShaderModule(device_, &shaderInfo, nullptr, &shader), "create probe shader module");
    VkComputePipelineCreateInfo pipelineInfo{};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    pipelineInfo.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT,
                          shader, "main", nullptr};
    pipelineInfo.layout = resources_.layout;
    const VkResult pipelineResult =
        vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &resources_.pipeline);
    vkDestroyShaderModule(device_, shader, nullptr);
    vkCheck(pipelineResult, "create probe compute pipeline");

    const std::array<VkDescriptorPoolSize, 2> poolSizes{
        {{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 3}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}}};
    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets = 1;
    poolInfo.poolSizeCount = static_cast<uint32_t>(poolSizes.size());
    poolInfo.pPoolSizes = poolSizes.data();
    vkCheck(vkCreateDescriptorPool(device_, &poolInfo, nullptr, &resources_.pool), "create probe descriptor pool");
    VkDescriptorSetAllocateInfo setInfo{};
    setInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    setInfo.descriptorPool = resources_.pool;
    setInfo.descriptorSetCount = 1;
    setInfo.pSetLayouts = &resources_.dsl;
    vkCheck(vkAllocateDescriptorSets(device_, &setInfo, &resources_.set), "allocate probe descriptor set");

    done_ = false;
    pendingSlot_ = -1;
    pendingTimestamp_ = 0;
}

void RawIntegrityProbe::record(VkCommandBuffer command, VkImageView rawView, VkImageView linearView,
                               VkImageView displayView, VkImage linearImage, VkImage displayImage, uint32_t slotIndex,
                               uint64_t timestampNs) {
    if (!readyForCapture()) return;

    const std::array<VkDescriptorImageInfo, 3> images{{{VK_NULL_HANDLE, rawView, VK_IMAGE_LAYOUT_GENERAL},
                                                       {VK_NULL_HANDLE, linearView, VK_IMAGE_LAYOUT_GENERAL},
                                                       {VK_NULL_HANDLE, displayView, VK_IMAGE_LAYOUT_GENERAL}}};
    const VkDescriptorBufferInfo buffer{resources_.buffer, 0, VK_WHOLE_SIZE};
    std::array<VkWriteDescriptorSet, 4> writes{};
    for (uint32_t i = 0; i < 4; ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = resources_.set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = i < 3 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        if (i < 3)
            writes[i].pImageInfo = &images[i];
        else
            writes[i].pBufferInfo = &buffer;
    }
    vkUpdateDescriptorSets(device_, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);

    std::array<VkImageMemoryBarrier, 2> barriers{};
    barriers[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barriers[0].srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    barriers[0].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    barriers[0].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    barriers[0].newLayout = VK_IMAGE_LAYOUT_GENERAL;
    barriers[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barriers[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barriers[0].image = linearImage;
    barriers[0].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    barriers[1] = barriers[0];
    barriers[1].image = displayImage;
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0,
                         nullptr, 0, nullptr, static_cast<uint32_t>(barriers.size()), barriers.data());

    vkCmdFillBuffer(command, resources_.buffer, 0, VK_WHOLE_SIZE, 0xdeadbeefu);
    VkBufferMemoryBarrier bufferBarrier{};
    bufferBarrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    bufferBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    bufferBarrier.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    bufferBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bufferBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bufferBarrier.buffer = resources_.buffer;
    bufferBarrier.size = VK_WHOLE_SIZE;
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr,
                         1, &bufferBarrier, 0, nullptr);

    const Push push{rawWidth_, rawHeight_, outputWidth_, outputHeight_};
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, resources_.pipeline);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, resources_.layout, 0, 1, &resources_.set, 0,
                            nullptr);
    vkCmdPushConstants(command, resources_.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(command, 8, 8, 1);

    bufferBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    bufferBarrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1,
                         &bufferBarrier, 0, nullptr);

    pendingSlot_ = static_cast<int>(slotIndex);
    pendingTimestamp_ = timestampNs;
}

float RawIntegrityProbe::wordToFloat(uint32_t word) {
    float value = 0.0f;
    std::memcpy(&value, &word, sizeof(value));
    return value;
}

void RawIntegrityProbe::complete(uint32_t slotIndex) {
    if (pendingSlot_ != static_cast<int>(slotIndex) || done_ || resources_.mapped == nullptr) return;
    if (!resources_.coherent) {
        VkMappedMemoryRange range{};
        range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        range.memory = resources_.memory;
        range.offset = 0;
        range.size = VK_WHOLE_SIZE;
        vkCheck(vkInvalidateMappedMemoryRanges(device_, 1, &range), "invalidate probe memory");
    }

    const auto* words = static_cast<const uint32_t*>(resources_.mapped);
    uint32_t sentinelWords = 0, coordinateErrors = 0;
    uint32_t rawMin = UINT32_MAX, rawMax = 0, finiteLinear = 0, finiteDisplay = 0;
    double rawSum = 0.0, rawDx = 0.0, rawDy = 0.0;
    double linearDx = 0.0, linearDy = 0.0, displayDx = 0.0, displayDy = 0.0;
    std::array<uint32_t, kDenseSamples> rawValues{};
    std::array<double, kDenseSamples> linearLuma{}, displayLuma{};
    const uint32_t centerX = (rawWidth_ / 2u) & ~1u;
    const uint32_t centerY = (rawHeight_ / 2u) & ~1u;
    const uint32_t startX = (centerX >= kDense ? centerX - kDense : 0u) & ~1u;
    const uint32_t startY = (centerY >= kDense ? centerY - kDense : 0u) & ~1u;
    for (uint32_t i = 0; i < kDenseSamples; ++i) {
        const uint32_t base = i * kDenseSampleWords;
        for (uint32_t k = 0; k < kDenseSampleWords; ++k)
            if (words[base + k] == 0xdeadbeefu) ++sentinelWords;
        const uint32_t gx = i % kDense, gy = i / kDense;
        const uint32_t rx = std::min(startX + gx * 2u, rawWidth_ - 1u);
        const uint32_t ry = std::min(startY + gy * 2u, rawHeight_ - 1u);
        const uint32_t expected = (ry << 16u) | (rx & 0xffffu);
        if (words[base + 7] != expected) ++coordinateErrors;
        const uint32_t raw = words[base + 0];
        rawValues[i] = raw;
        rawMin = std::min(rawMin, raw);
        rawMax = std::max(rawMax, raw);
        rawSum += raw;
        const float lr = wordToFloat(words[base + 1]), lg = wordToFloat(words[base + 2]),
                    lb = wordToFloat(words[base + 3]);
        const float dr = wordToFloat(words[base + 4]), dg = wordToFloat(words[base + 5]),
                    db = wordToFloat(words[base + 6]);
        if (std::isfinite(lr) && std::isfinite(lg) && std::isfinite(lb)) ++finiteLinear;
        if (std::isfinite(dr) && std::isfinite(dg) && std::isfinite(db)) ++finiteDisplay;
        linearLuma[i] = (static_cast<double>(lr) + lg + lb) / 3.0;
        displayLuma[i] = (static_cast<double>(dr) + dg + db) / 3.0;
    }

    uint32_t dxCount = 0, dyCount = 0;
    for (uint32_t y = 0; y < kDense; ++y)
        for (uint32_t x = 0; x < kDense; ++x) {
            const uint32_t i = y * kDense + x;
            if (x) {
                const uint32_t j = i - 1;
                rawDx += std::abs(static_cast<double>(rawValues[i]) - rawValues[j]);
                linearDx += std::abs(linearLuma[i] - linearLuma[j]);
                displayDx += std::abs(displayLuma[i] - displayLuma[j]);
                ++dxCount;
            }
            if (y) {
                const uint32_t j = i - kDense;
                rawDy += std::abs(static_cast<double>(rawValues[i]) - rawValues[j]);
                linearDy += std::abs(linearLuma[i] - linearLuma[j]);
                displayDy += std::abs(displayLuma[i] - displayLuma[j]);
                ++dyCount;
            }
        }
    rawDx /= std::max(1u, dxCount);
    linearDx /= std::max(1u, dxCount);
    displayDx /= std::max(1u, dxCount);
    rawDy /= std::max(1u, dyCount);
    linearDy /= std::max(1u, dyCount);
    displayDy /= std::max(1u, dyCount);
    const auto ratio = [](double a, double b) { return a / std::max(b, 1.0e-9); };

    std::ostringstream summary;
    summary << "DENSE_STAGE_PROBE timestampNs=" << pendingTimestamp_ << " rawWindowStart=" << startX << ',' << startY
            << " rawStep=2 size=64x64"
            << " rawMin=" << rawMin << " rawMax=" << rawMax << " rawMean=" << rawSum / kDenseSamples
            << " rawDxDy=" << ratio(rawDx, rawDy) << " linearFinite=" << finiteLinear << '/' << kDenseSamples
            << " linearDxDy=" << ratio(linearDx, linearDy) << " displayFinite=" << finiteDisplay << '/' << kDenseSamples
            << " displayDxDy=" << ratio(displayDx, displayDy) << " sentinelWords=" << sentinelWords
            << " coordinateErrors=" << coordinateErrors;
    __android_log_print(ANDROID_LOG_INFO, kTag, "%s", summary.str().c_str());
    emit(summary.str());

    for (uint32_t y = 0; y < kDense; ++y) {
        double rr = 0, ll = 0, dd = 0;
        for (uint32_t x = 0; x < kDense; ++x) {
            const auto i = y * kDense + x;
            rr += rawValues[i];
            ll += linearLuma[i];
            dd += displayLuma[i];
        }
        std::ostringstream row;
        row << "DENSE_ROW y=" << y << " rawMean=" << rr / kDense << " linearMean=" << ll / kDense
            << " displayMean=" << dd / kDense;
        emit(row.str());
    }
    for (uint32_t x = 0; x < kDense; ++x) {
        double rr = 0, ll = 0, dd = 0;
        for (uint32_t y = 0; y < kDense; ++y) {
            const auto i = y * kDense + x;
            rr += rawValues[i];
            ll += linearLuma[i];
            dd += displayLuma[i];
        }
        std::ostringstream col;
        col << "DENSE_COL x=" << x << " rawMean=" << rr / kDense << " linearMean=" << ll / kDense
            << " displayMean=" << dd / kDense;
        emit(col.str());
    }

    uint32_t bottomSentinels = 0, bottomCoordErrors = 0;
    for (uint32_t gy = 0; gy < kBottomH; ++gy) {
        uint32_t mn = UINT32_MAX, mx = 0, zeros = 0;
        double sum = 0, evenSum = 0, oddSum = 0;
        uint32_t evenN = 0, oddN = 0;
        const uint32_t by = rawHeight_ - kBottomH + gy;
        for (uint32_t gx = 0; gx < kBottomW; ++gx) {
            const uint32_t base = kDenseWords + (gy * kBottomW + gx) * kBottomSampleWords;
            if (words[base] == 0xdeadbeefu || words[base + 1] == 0xdeadbeefu)
                ++bottomSentinels;
            const uint32_t bx = (gx * (rawWidth_ - 1u)) / (kBottomW - 1u);
            const uint32_t expected = (by << 16u) | (bx & 0xffffu);
            if (words[base + 1] != expected) ++bottomCoordErrors;
            const uint32_t value = words[base];
            mn = std::min(mn, value);
            mx = std::max(mx, value);
            sum += value;
            if (value == 0) ++zeros;
            if ((bx & 1u) == 0) {
                evenSum += value;
                ++evenN;
            } else {
                oddSum += value;
                ++oddN;
            }
        }
        std::ostringstream edge;
        edge << "BOTTOM_EDGE_ROW rawY=" << by << " min=" << mn << " max=" << mx << " mean=" << sum / kBottomW
             << " zeroCount=" << zeros << '/' << kBottomW << " evenXMean=" << (evenN ? evenSum / evenN : 0.0)
             << " oddXMean=" << (oddN ? oddSum / oddN : 0.0);
        emit(edge.str());
    }

    std::ostringstream edgeSummary;
    edgeSummary << "BOTTOM_EDGE_SUMMARY rows=" << (rawHeight_ - kBottomH) << ".." << (rawHeight_ - 1u)
                << " sampledColumns=32 sentinelWords=" << bottomSentinels << " coordinateErrors=" << bottomCoordErrors;
    emit(edgeSummary.str());
    emit(
        "PROBE_NOTE dense stage and bottom-edge probes are diagnostic only; no full-frame readback and no production "
        "shader changes");

    done_ = true;
    pendingSlot_ = -1;
}

void RawIntegrityProbe::reset() {
    if (device_ != VK_NULL_HANDLE) {
        if (resources_.mapped != nullptr && resources_.memory != VK_NULL_HANDLE)
            vkUnmapMemory(device_, resources_.memory);
        if (resources_.buffer != VK_NULL_HANDLE) vkDestroyBuffer(device_, resources_.buffer, nullptr);
        if (resources_.memory != VK_NULL_HANDLE) vkFreeMemory(device_, resources_.memory, nullptr);
        if (resources_.pool != VK_NULL_HANDLE) vkDestroyDescriptorPool(device_, resources_.pool, nullptr);
        if (resources_.pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device_, resources_.pipeline, nullptr);
        if (resources_.layout != VK_NULL_HANDLE) vkDestroyPipelineLayout(device_, resources_.layout, nullptr);
        if (resources_.dsl != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(device_, resources_.dsl, nullptr);
    }
    resources_ = {};
    pendingSlot_ = -1;
    pendingTimestamp_ = 0;
    done_ = false;
    rawWidth_ = rawHeight_ = outputWidth_ = outputHeight_ = 0;
}

}  // namespace rawrcam::diagnostics
