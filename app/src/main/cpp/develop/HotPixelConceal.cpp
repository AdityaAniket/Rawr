#include "develop/HotPixelConceal.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace rawrcam::develop {

std::size_t concealHotPixelsInPackedRaw16(std::vector<uint8_t>& raw16, uint32_t width, uint32_t height,
                                          const std::vector<int32_t>& hotPixelMap) noexcept {
    if (width == 0 || height == 0 || hotPixelMap.size() < 2) return 0;
    const std::size_t expectBytes = static_cast<std::size_t>(width) * height * sizeof(uint16_t);
    if (raw16.size() != expectBytes) return 0;
    auto* pixels = reinterpret_cast<uint16_t*>(raw16.data());

    std::size_t concealed = 0;
    const int32_t w = static_cast<int32_t>(width);
    const int32_t h = static_cast<int32_t>(height);
    for (std::size_t i = 0; i + 1 < hotPixelMap.size(); i += 2) {
        const int32_t x = hotPixelMap[i];
        const int32_t y = hotPixelMap[i + 1];
        if (x < 0 || y < 0 || x >= w || y >= h) continue;
        std::array<uint16_t, 4> candidates{};
        std::size_t n = 0;
        if (x - 2 >= 0) candidates[n++] = pixels[static_cast<std::size_t>(y) * width + (x - 2)];
        if (x + 2 < w) candidates[n++] = pixels[static_cast<std::size_t>(y) * width + (x + 2)];
        if (y - 2 >= 0) candidates[n++] = pixels[static_cast<std::size_t>(y - 2) * width + x];
        if (y + 2 < h) candidates[n++] = pixels[static_cast<std::size_t>(y + 2) * width + x];
        if (n == 0) continue;
        std::sort(candidates.begin(), candidates.begin() + n);
        const uint16_t median = (n % 2 == 1)
                                    ? candidates[n / 2]
                                    : static_cast<uint16_t>((candidates[n / 2 - 1] + candidates[n / 2] + 1) / 2);
        pixels[static_cast<std::size_t>(y) * width + x] = median;
        ++concealed;
    }
    return concealed;
}

SensorCleanupStats cleanupSensorOutliersAndRowBandingInPackedRaw16(std::vector<uint8_t>& raw16, uint32_t width,
                                                                  uint32_t height,
                                                                  uint32_t blackLevelApprox) noexcept {
    SensorCleanupStats stats{};
    if (width < 6 || height < 6) return stats;
    const std::size_t expectBytes = static_cast<std::size_t>(width) * height * sizeof(uint16_t);
    if (raw16.size() != expectBytes) return stats;
    auto* pixels = reinterpret_cast<uint16_t*>(raw16.data());
    const uint32_t black = blackLevelApprox;

    // Pass 1: 3x3 same-Bayer-phase (distance 2) isolated hot/dead pixel detector.
    for (uint32_t y = 2; y + 2 < height; ++y) {
        const std::size_t row = static_cast<std::size_t>(y) * width;
        const std::size_t rowM2 = static_cast<std::size_t>(y - 2) * width;
        const std::size_t rowP2 = static_cast<std::size_t>(y + 2) * width;
        for (uint32_t x = 2; x + 2 < width; ++x) {
            const uint32_t val = pixels[row + x];
            std::array<uint16_t, 8> nb{
                pixels[rowM2 + (x - 2)], pixels[rowM2 + x], pixels[rowM2 + (x + 2)],
                pixels[row + (x - 2)],                      pixels[row + (x + 2)],
                pixels[rowP2 + (x - 2)], pixels[rowP2 + x], pixels[rowP2 + (x + 2)],
            };
            auto nbMin = *std::min_element(nb.begin(), nb.end());
            auto nbMax = *std::max_element(nb.begin(), nb.end());
            const uint32_t minN = nbMin;
            const uint32_t maxN = nbMax;
            const uint32_t hiMargin = std::max<uint32_t>(32u, (maxN > black ? (maxN - black) / 2u : 0u));
            const bool isHot = val > maxN + hiMargin && val > black + 48u;
            const bool isDead = (minN > black + 48u) && (val + std::max<uint32_t>(32u, (minN - black) / 2u) < minN);
            if (isHot || isDead) {
                std::nth_element(nb.begin(), nb.begin() + 4, nb.end());
                const uint32_t upperMed = nb[4];
                const uint32_t lowerMed = *std::max_element(nb.begin(), nb.begin() + 4);
                pixels[row + x] = static_cast<uint16_t>((lowerMed + upperMed + 1u) / 2u);
                ++stats.hotPixelsFixed;
            }
        }
    }

    // Pass 2: Gentle shadow horizontal row-banding bias removal (same-phase rows).
    const uint32_t darkCeiling = black + 96u;
    const uint32_t minDarkCount = std::max<uint32_t>(16u, width / 4u);
    std::vector<float> rowDarkMean(height, 0.0f);
    std::vector<uint8_t> rowValid(height, 0u);
    for (uint32_t y = 0; y < height; ++y) {
        const std::size_t row = static_cast<std::size_t>(y) * width;
        uint64_t sum = 0;
        uint32_t cnt = 0;
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t v = pixels[row + x];
            if (v <= darkCeiling) {
                sum += v;
                ++cnt;
            }
        }
        if (cnt >= minDarkCount) {
            rowDarkMean[y] = static_cast<float>(sum) / static_cast<float>(cnt);
            rowValid[y] = 1u;
        }
    }
    for (uint32_t y = 4; y + 4 < height; ++y) {
        if (!rowValid[y]) continue;
        float refSum = 0.0f;
        int refCnt = 0;
        for (int dy : {-4, -2, 2, 4}) {
            const uint32_t ry = static_cast<uint32_t>(static_cast<int32_t>(y) + dy);
            if (rowValid[ry]) {
                refSum += rowDarkMean[ry];
                ++refCnt;
            }
        }
        if (refCnt < 2) continue;
        const float biasF = rowDarkMean[y] - (refSum / static_cast<float>(refCnt));
        const int32_t bias = static_cast<int32_t>(std::lround(std::clamp(biasF, -6.0f, 6.0f)));
        if (bias == 0) continue;
        const std::size_t row = static_cast<std::size_t>(y) * width;
        for (uint32_t x = 0; x < width; ++x) {
            const int32_t v = static_cast<int32_t>(pixels[row + x]);
            if (v <= static_cast<int32_t>(darkCeiling)) {
                pixels[row + x] = static_cast<uint16_t>(std::max<int32_t>(0, v - bias));
            }
        }
        ++stats.rowsDebanded;
    }

    return stats;
}

}  // namespace rawrcam::develop
