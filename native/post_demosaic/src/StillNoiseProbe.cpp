#include "post_demosaic/StillNoiseProbe.h"

#include <vector>

#include "chroma_tiles.h"

namespace rawr::post {

StillNoiseProbe::StillNoiseProbe(VkPhysicalDevice physicalDevice, VkDevice device)
    : tiles_(std::make_unique<raw_denoise::ChromaNoiseTiles>(
          physicalDevice, device,
          raw_denoise::ChromaSpirv{reinterpret_cast<const uint32_t*>(chroma_tiles_spv), chroma_tiles_spv_size / 4u})) {}

StillNoiseProbe::~StillNoiseProbe() = default;

void StillNoiseProbe::record(VkCommandBuffer command, VkImageView sourceView, uint32_t width, uint32_t height) {
    width_ = width;
    height_ = height;
    tiles_->record(command, sourceView, width, height);
}

raw_denoise::NoiseEstimate StillNoiseProbe::fit(const rawr::shading::LensShadingMapView& shading, bool merged) const {
    if (!width_ || !height_) return {};
    std::vector<raw_denoise::NoiseTile> tiles = tiles_->read();
    if (shading.valid()) {
        raw_denoise::ChromaShading sh{};
        sh.gains = shading.gains;
        sh.width = shading.width;
        sh.height = shading.height;
        raw_denoise::unshadeTiles(tiles.data(), tiles.size(), sh, width_, height_);
    }
    return raw_denoise::fitNoiseModel(tiles.data(), tiles.size(), merged ? 0.58f : 0.42f);
}

}  // namespace rawr::post
