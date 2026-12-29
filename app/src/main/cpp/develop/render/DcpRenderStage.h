#pragma once
#include <array>

#include "color/DcpProfile.h"
#include "rawr/vk/DeviceObjects.h"
namespace rawrcam::develop::rendered {
// One instance per in-flight frame. Call only after that frame's fence retires.
// Edits white-balanced camera RGB in place, returning to the same basis so
// film, tonemap and HDR consumers keep their existing color-space contracts.
class DcpRenderStage final {
   public:
    // [realtime] instances (viewfinder, video) read debug.rawr.dcp_vf: 0 the tables in host memory
    // as before, 1 in the GPU's own memory, 2 (default) the hue/sat maps as 3D textures the GPU interpolates (fp16,
    // ~3 fetches a pixel instead of ~70 reads). Other instances (photos, the DNG renderer) use 1: same maths.
    DcpRenderStage(VkPhysicalDevice physical, VkDevice device, bool realtime = false);
    void record(VkCommandBuffer command, const color::DcpProfilePtr& profile, const std::array<float, 9>& cameraToSrgb,
                float weight1, uint32_t width, uint32_t height, VkImageView first, VkImageView second = VK_NULL_HANDLE,
                bool toneCurve = true);

   private:
    VkPhysicalDevice physical_;
    VkDevice device_;
    rawr::vk::DeviceObjects objects_, storage_;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    VkPipeline texturePipeline_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    std::array<VkImageView, 3> maps_{};
    bool realtime_ = false;
    int mode_ = 1;
    int uploadedMode_ = -1;
    uint32_t records_ = 0;
    void readMode();
    void upload(VkCommandBuffer command, const color::DcpProfilePtr& profile, bool toneCurve);
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, 2> sets_{};
    VkBuffer buffer_ = VK_NULL_HANDLE;
    color::DcpProfilePtr profile_;
    bool toneCurve_ = true;
    std::array<float, 9> singularMatrix_{};
    color::DcpProfilePtr singularProfile_;
};
}  // namespace rawrcam::develop::rendered
