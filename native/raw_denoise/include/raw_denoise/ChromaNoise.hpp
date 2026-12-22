#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>
#include <vulkan/vulkan.h>

#include "raw_denoise/ChromaDenoise.hpp"

namespace raw_denoise {

// Per 32x32 tile of the green channel: mean level, robust fine-band noise sigma (median |g - gauss(g,1)| * 1.4826) and the fraction of exact zeros.
struct NoiseTile {
    float level = 0.0f, sigma = 0.0f, zeroFraction = 0.0f;
    float x = 0.0f, y = 0.0f;  // tile centre, full-resolution pixels
};

// Lens-shaded input: level and sigma of every tile back to sensor values (divided by the tile's green gain), so the fit sees one noise model.
void unshadeTiles(NoiseTile* tiles, size_t count, const ChromaShading& shading, uint32_t imageWidth, uint32_t imageHeight);

struct NoiseEstimate {
    float a = 0.0f, b = 0.0f;  // green-channel variance = a * level + b (demosaiced, normalised domain)
    bool valid = false;
};

// Image-only noise model. Per level bin the flattest tiles (15th percentile of tile sigma) give the fine-band noise; its black-clip loss is modelled
// (empirical table) and the fraction of zero samples anchors the dark levels. `kappa` is the fine-band response of the estimator (0.42 for single
// frames; merged inputs are rescaled afterwards from their chroma bands, see ChromaDenoise). b is kept <= maxCrossover * a (0 = no ceiling), as
// chroma_fit.comp does on the GPU.
NoiseEstimate fitNoiseModel(const NoiseTile* tiles, size_t count, float kappa = 0.42f, float maxCrossover = kMaxNoiseCrossover);

// GPU tile statistics for fitNoiseModel. record() adds one dispatch plus a copy into a host-visible buffer; read() is valid once the submission finished.
class ChromaNoiseTiles {
   public:
    ChromaNoiseTiles(VkPhysicalDevice physicalDevice, VkDevice device, ChromaSpirv tilesShader);
    ~ChromaNoiseTiles();
    ChromaNoiseTiles(const ChromaNoiseTiles&) = delete;
    ChromaNoiseTiles& operator=(const ChromaNoiseTiles&) = delete;

    void record(VkCommandBuffer command, VkImageView srcView, uint32_t width, uint32_t height);
    std::vector<NoiseTile> read() const;
    // The statistics on the GPU (vec4 per tile: level, sigma, zero fraction; row-major, every stride-th 32x32 tile), for ChromaDenoise::recordMeasure.
    VkBuffer buffer() const noexcept;
    uint32_t tilesPerRow() const noexcept;
    uint32_t tileRows() const noexcept;
    uint32_t stride() const noexcept;

   private:
    struct Impl;
    Impl* impl_ = nullptr;
};

}  // namespace raw_denoise
