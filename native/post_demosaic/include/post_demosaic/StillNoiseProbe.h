#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>
#include <memory>

#include <raw_denoise/ChromaNoise.hpp>

#include "rawr/shading/LensShadingMapView.h"

namespace rawr::post {

// The noise model of a still before anything changes it, for stages that run ahead of the chroma denoise (fine-detail
// capture sharpening gates its boost on it). Same measurement as the denoise: per-tile fine-band statistics of the
// green channel on the GPU (one dispatch, ~0.5 ms at 12 MP), then the CPU fit once the caller's submission finished.
class StillNoiseProbe final {
   public:
    StillNoiseProbe(VkPhysicalDevice physicalDevice, VkDevice device);
    ~StillNoiseProbe();
    StillNoiseProbe(const StillNoiseProbe&) = delete;
    StillNoiseProbe& operator=(const StillNoiseProbe&) = delete;

    // Records the tile statistics of the demosaiced pre-WB RGBA16F image (GENERAL layout, prior writes visible).
    void record(VkCommandBuffer command, VkImageView sourceView, uint32_t width, uint32_t height);
    // After the submission holding record() has finished: tiles unshaded by the lens-shading map the image carries (the
    // map spans the image), fine-band response 0.58 for merges and 0.42 for single frames, no merged level step.
    // valid = false when the image cannot be measured.
    [[nodiscard]] raw_denoise::NoiseEstimate fit(const rawr::shading::LensShadingMapView& shading, bool merged) const;

   private:
    std::unique_ptr<raw_denoise::ChromaNoiseTiles> tiles_;
    uint32_t width_ = 0, height_ = 0;
};

}  // namespace rawr::post
