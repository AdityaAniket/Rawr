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

std::size_t concealIsolatedSensorOutliersInPackedRaw16(std::vector<uint8_t>& raw16, uint32_t width, uint32_t height,
                                                       uint32_t blackLevelApprox) noexcept {
    if (width < 6 || height < 6) return 0;
    const std::size_t expectBytes = static_cast<std::size_t>(width) * height * sizeof(uint16_t);
    if (raw16.size() != expectBytes) return 0;
    auto* pixels = reinterpret_cast<uint16_t*>(raw16.data());
    const uint32_t black = blackLevelApprox;
    std::size_t fixed = 0;

    // 1. Ultra-conservative 3x3 same-Bayer-phase isolated hot/dead-pixel outlier removal.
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
            const uint32_t minN = *std::min_element(nb.begin(), nb.end());
            const uint32_t maxN = *std::max_element(nb.begin(), nb.end());
            const uint32_t maxAboveBlack = (maxN > black) ? (maxN - black) : 0u;
            const bool isHot = (val > black + 128u) && (val > black + maxAboveBlack * 3u + 128u);
            const bool isDead = (minN > black + 128u) && (val * 3u + 128u < minN);
            if (isHot || isDead) {
                std::nth_element(nb.begin(), nb.begin() + 4, nb.end());
                const uint32_t upperMed = nb[4];
                const uint32_t lowerMed = *std::max_element(nb.begin(), nb.begin() + 4);
                pixels[row + x] = static_cast<uint16_t>((lowerMed + upperMed + 1u) / 2u);
                ++fixed;
            }
        }
    }

    // 2. Smoothly-ramped shadow row-banding bias removal (max +-4 ADU, zero step discontinuity).
    const uint32_t darkCeiling = black + 96u;
    const uint32_t minDarkCount = std::max<uint32_t>(16u, (width * 3u) / 4u);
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
        if (refCnt < 3) continue;
        const float biasF = rowDarkMean[y] - (refSum / static_cast<float>(refCnt));
        if (std::fabs(biasF) < 2.0f) continue;
        const float clampedBias = std::clamp(biasF, -4.0f, 4.0f);
        const std::size_t row = static_cast<std::size_t>(y) * width;
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t v = pixels[row + x];
            if (v < darkCeiling) {
                const float w = (v <= black) ? 1.0f : (static_cast<float>(darkCeiling - v) / 96.0f);
                const int32_t adj = static_cast<int32_t>(std::lround(clampedBias * w));
                pixels[row + x] = static_cast<uint16_t>(std::max<int32_t>(0, static_cast<int32_t>(v) - adj));
            }
        }
    }

    return fixed;
}

}  // namespace rawrcam::develop
