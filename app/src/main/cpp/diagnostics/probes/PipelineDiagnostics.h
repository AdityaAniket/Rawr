#pragma once

#include <vulkan/vulkan.h>

#include <array>
#include <cstddef>
#include <cstdint>

#include "imaging/FrameLimits.h"

namespace rawrcam::diagnostics {

// The developer test patterns drawn into the viewfinder (launch extra diagnostic_mode).
class PipelineDiagnostics final {
   public:
    PipelineDiagnostics() = default;
    ~PipelineDiagnostics();

    PipelineDiagnostics(const PipelineDiagnostics&) = delete;
    PipelineDiagnostics& operator=(const PipelineDiagnostics&) = delete;

    void initialize(VkDevice device, uint32_t previewWidth, uint32_t previewHeight,
                    const std::array<VkImageView, rawrcam::imaging::kRealtimeFramesInFlight>& linearViews,
                    const std::array<VkImageView, rawrcam::imaging::kRealtimeFramesInFlight>& tonemappedViews);
    void reset();

    void recordLinearPattern(VkCommandBuffer command, uint32_t slotIndex) const;
    void recordTonePattern(VkCommandBuffer command, uint32_t slotIndex) const;

   private:
    struct PatternPipeline {
        VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        std::array<VkDescriptorSet, rawrcam::imaging::kRealtimeFramesInFlight> sets{};
    };
    struct PatternPush {
        uint32_t width;
        uint32_t height;
    };

    VkShaderModule createShaderModule(const unsigned char* bytes, size_t size) const;
    PatternPipeline createPatternPipeline(
        const unsigned char* bytes, size_t size,
        const std::array<VkImageView, rawrcam::imaging::kRealtimeFramesInFlight>& targetViews);
    void destroyPatternPipeline(PatternPipeline& pipeline);
    void recordPattern(VkCommandBuffer command, const PatternPipeline& pipeline, uint32_t slotIndex) const;

    VkDevice device_ = VK_NULL_HANDLE;
    uint32_t previewWidth_ = 0;
    uint32_t previewHeight_ = 0;
    PatternPipeline linearPattern_{};
    PatternPipeline tonePattern_{};
};

}  // namespace rawrcam::diagnostics
