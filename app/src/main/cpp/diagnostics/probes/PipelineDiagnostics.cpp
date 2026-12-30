#include "PipelineDiagnostics.h"

#include <array>
#include <stdexcept>

#include "diagnostic_linear_pattern.h"
#include "diagnostic_tone_pattern.h"

namespace rawrcam::diagnostics {
namespace {
void vkCheck(VkResult result, const char* operation) {
    if (result != VK_SUCCESS) throw std::runtime_error(std::string(operation) + " VkResult=" + std::to_string(result));
}
}  // namespace

PipelineDiagnostics::~PipelineDiagnostics() { reset(); }

void PipelineDiagnostics::initialize(
    VkDevice device, uint32_t previewWidth, uint32_t previewHeight,
    const std::array<VkImageView, rawrcam::imaging::kRealtimeFramesInFlight>& linearViews,
    const std::array<VkImageView, rawrcam::imaging::kRealtimeFramesInFlight>& tonemappedViews) {
    reset();
    device_ = device;
    previewWidth_ = previewWidth;
    previewHeight_ = previewHeight;
    linearPattern_ =
        createPatternPipeline(diagnostic_linear_pattern_spv, diagnostic_linear_pattern_spv_size, linearViews);
    tonePattern_ =
        createPatternPipeline(diagnostic_tone_pattern_spv, diagnostic_tone_pattern_spv_size, tonemappedViews);
}

VkShaderModule PipelineDiagnostics::createShaderModule(const unsigned char* bytes, size_t size) const {
    VkShaderModuleCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    info.codeSize = size;
    info.pCode = reinterpret_cast<const uint32_t*>(bytes);
    VkShaderModule module = VK_NULL_HANDLE;
    vkCheck(vkCreateShaderModule(device_, &info, nullptr, &module), "diagnostic shader module");
    return module;
}

PipelineDiagnostics::PatternPipeline PipelineDiagnostics::createPatternPipeline(
    const unsigned char* bytes, size_t size,
    const std::array<VkImageView, rawrcam::imaging::kRealtimeFramesInFlight>& targetViews) {
    PatternPipeline out{};
    VkDescriptorSetLayoutBinding binding{};
    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutCreateInfo dslInfo{};
    dslInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dslInfo.bindingCount = 1;
    dslInfo.pBindings = &binding;
    vkCheck(vkCreateDescriptorSetLayout(device_, &dslInfo, nullptr, &out.dsl), "diagnostic pattern dsl");
    VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PatternPush)};
    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &out.dsl;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &push;
    vkCheck(vkCreatePipelineLayout(device_, &layoutInfo, nullptr, &out.layout), "diagnostic pattern layout");
    VkShaderModule module = createShaderModule(bytes, size);
    VkPipelineShaderStageCreateInfo stage{};
    stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    stage.module = module;
    stage.pName = "main";
    VkComputePipelineCreateInfo pipelineInfo{};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    pipelineInfo.stage = stage;
    pipelineInfo.layout = out.layout;
    const VkResult result = vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &out.pipeline);
    vkDestroyShaderModule(device_, module, nullptr);
    vkCheck(result, "diagnostic pattern pipeline");
    VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, rawrcam::imaging::kRealtimeFramesInFlight};
    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets = rawrcam::imaging::kRealtimeFramesInFlight;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    vkCheck(vkCreateDescriptorPool(device_, &poolInfo, nullptr, &out.pool), "diagnostic pattern pool");
    std::array<VkDescriptorSetLayout, rawrcam::imaging::kRealtimeFramesInFlight> layouts{};
    layouts.fill(out.dsl);
    VkDescriptorSetAllocateInfo setInfo{};
    setInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    setInfo.descriptorPool = out.pool;
    setInfo.descriptorSetCount = rawrcam::imaging::kRealtimeFramesInFlight;
    setInfo.pSetLayouts = layouts.data();
    vkCheck(vkAllocateDescriptorSets(device_, &setInfo, out.sets.data()), "diagnostic pattern sets");
    for (uint32_t i = 0; i < rawrcam::imaging::kRealtimeFramesInFlight; ++i) {
        VkDescriptorImageInfo imageInfo{VK_NULL_HANDLE, targetViews[i], VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = out.sets[i];
        write.dstBinding = 0;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        write.pImageInfo = &imageInfo;
        vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
    }
    return out;
}

void PipelineDiagnostics::recordPattern(VkCommandBuffer command, const PatternPipeline& pipeline,
                                        uint32_t slotIndex) const {
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline.pipeline);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline.layout, 0, 1,
                            &pipeline.sets.at(slotIndex), 0, nullptr);
    const PatternPush push{previewWidth_, previewHeight_};
    vkCmdPushConstants(command, pipeline.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(command, (previewWidth_ + 7u) / 8u, (previewHeight_ + 7u) / 8u, 1);
}

void PipelineDiagnostics::recordLinearPattern(VkCommandBuffer command, uint32_t slotIndex) const {
    recordPattern(command, linearPattern_, slotIndex);
}
void PipelineDiagnostics::recordTonePattern(VkCommandBuffer command, uint32_t slotIndex) const {
    recordPattern(command, tonePattern_, slotIndex);
}

void PipelineDiagnostics::destroyPatternPipeline(PatternPipeline& pipeline) {
    if (pipeline.pool) vkDestroyDescriptorPool(device_, pipeline.pool, nullptr);
    if (pipeline.pipeline) vkDestroyPipeline(device_, pipeline.pipeline, nullptr);
    if (pipeline.layout) vkDestroyPipelineLayout(device_, pipeline.layout, nullptr);
    if (pipeline.dsl) vkDestroyDescriptorSetLayout(device_, pipeline.dsl, nullptr);
    pipeline = {};
}

void PipelineDiagnostics::reset() {
    if (device_ != VK_NULL_HANDLE) {
        destroyPatternPipeline(linearPattern_);
        destroyPatternPipeline(tonePattern_);
    }
    linearPattern_ = {};
    tonePattern_ = {};
    previewWidth_ = previewHeight_ = 0;
}

}  // namespace rawrcam::diagnostics
