#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace rawrcam::develop {

// Median-conceals listed hot pixels in a tightly-packed RAW16 image.
std::size_t concealHotPixelsInPackedRaw16(std::vector<uint8_t>& raw16, uint32_t width, uint32_t height,
                                          const std::vector<int32_t>& hotPixelMap) noexcept;

// Ultra-conservative 3x3 same-Bayer-phase isolated hot/dead-pixel outlier removal
// (3x + 128 threshold) so real detail and gradients are never touched.
std::size_t concealIsolatedSensorOutliersInPackedRaw16(std::vector<uint8_t>& raw16, uint32_t width, uint32_t height,
                                                       uint32_t blackLevelApprox) noexcept;

}  // namespace rawrcam::develop
