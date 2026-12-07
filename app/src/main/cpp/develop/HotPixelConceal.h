#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace rawrcam::develop {

struct SensorCleanupStats {
    std::size_t hotPixelsFixed = 0;
    std::size_t rowsDebanded = 0;
};

// Median-conceals listed hot pixels in a tightly-packed RAW16 image.
std::size_t concealHotPixelsInPackedRaw16(std::vector<uint8_t>& raw16, uint32_t width, uint32_t height,
                                          const std::vector<int32_t>& hotPixelMap) noexcept;

// 3x3 same-Bayer-phase outlier (hot/dead pixel) concealment and gentle shadow
// horizontal row-banding bias removal on tightly-packed RAW16.
SensorCleanupStats cleanupSensorOutliersAndRowBandingInPackedRaw16(std::vector<uint8_t>& raw16, uint32_t width,
                                                                  uint32_t height,
                                                                  uint32_t blackLevelApprox) noexcept;

}  // namespace rawrcam::develop
