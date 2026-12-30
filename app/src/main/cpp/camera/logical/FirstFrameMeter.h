#pragma once

// Rawr 17U fork (Dec 25): a lens switch's first frame, metered on the CPU before it is shown.
//
// Rawr AE keeps one exposure state per lens. A lens that comes back took its old one, right after a second or two and
// wrong once the phone has pointed elsewhere: on Dec 25 the tele, last used in the shade 10 s before, came back over
// 2 EV too bright on the sky for two frames, and took 0.6 s to settle. The GPU's meter answers one or two frames later,
// so this reads the same histograms (image_scopes' scene_exposure_measure.comp) from the RAW itself.
//
// Plain C++, tested in tests/native/first_frame_meter_test.cpp.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "image_scopes/types.h"

namespace rawrcam::camera {

struct FirstFrameInput {
    const uint8_t* base = nullptr;  // RAW16
    size_t rowBytes = 0;
    uint32_t width = 0, height = 0;
    uint32_t cfa = 0;                 // 0 RGGB, 1 GRBG, 2 GBRG, 3 BGGR
    uint32_t cfaBlock = 1;            // side of the same-colour blocks: 2 on the in-sensor zoom lenses
    std::array<float, 4> black{};     // R, Gr, Gb, B
    float white = 0.0f;
    std::array<float, 4> wb{};        // R, Gr, Gb, B
    std::array<float, 3> lumaRow{};   // camera RGB (after wb) -> luma
    // Rawr 17U fork (Dec 28): while recording the GPU's meter reads the picture before the white balance (VideoFastPath's meter image,
    // the full path's demosaic), against the same ceilings. Read after it here, each new lens counted 0.3 to 0.5 EV brighter and came
    // on that much too dark (Paulo's beach recording, Dec 28).
    bool beforeWb = false;
    const float* shading = nullptr;   // 4 gains (R, Gr, Gb, B) a point, row by row; none = 1
    uint32_t shadingWidth = 0, shadingHeight = 0;
    std::array<float, 4> area{0.0f, 0.0f, 1.0f, 1.0f};  // the part of the frame shown (the recording's crop)
    std::array<float, 4> spot{}, focus{};               // of the full frame; all zero = none
    uint32_t weighting = 0;                             // image_scopes::SceneWeighting
};

struct FirstFrameStats {
    image_scopes::SceneExposureStatsData data;
    float clipLuma = 0.0f;
};

inline FirstFrameStats meterFirstFrame(const FirstFrameInput& in, uint32_t columns = 192) {
    namespace is = image_scopes;
    FirstFrameStats out;
    if (!in.base || in.width < 64 || in.height < 64 || in.rowBytes < size_t(in.width) * 2u) return out;
    // Rawr 17U fork (Dec 28): read as plain Bayer, a 2x2 block gave one colour as all four, and the 1x ISZ came on too bright.
    const uint32_t block = std::clamp(in.cfaBlock, 1u, 4u), cell = 2u * block;
    static constexpr uint8_t kSite[4][4] = {{0, 1, 2, 3}, {1, 0, 3, 2}, {2, 3, 0, 1}, {3, 2, 1, 0}};
    const auto& site = kSite[in.cfa & 3u];
    const std::array<float, 3> ceiling{in.wb[0], 0.5f * (in.wb[1] + in.wb[2]), in.wb[3]};
    for (size_t c = 0; c < 3; ++c) out.clipLuma += 0.9f * in.lumaRow[c] * ceiling[c];
    const auto bin = [](float y) -> uint32_t {
        constexpr float perEv = float(is::kSceneExposureBins) / (is::kSceneExposureMaxEv - is::kSceneExposureMinEv);
        return y > 0.0f ? uint32_t(std::clamp((std::log2(y) - is::kSceneExposureMinEv) * perEv, 0.0f,
                                              float(is::kSceneExposureBins - 2u)))
                        : 0u;
    };
    const auto inside = [](const std::array<float, 4>& r, float x, float y) {
        return x >= r[0] && x < r[2] && y >= r[1] && y < r[3];
    };
    const auto set = [](const std::array<float, 4>& r) { return r[2] > r[0] && r[3] > r[1]; };
    const float areaW = in.area[2] - in.area[0], areaH = in.area[3] - in.area[1];
    if (!(areaW > 0.0f) || !(areaH > 0.0f) || columns == 0) return out;
    const float shownW = areaW * float(in.width), shownH = areaH * float(in.height);
    const uint32_t rows = std::max(1u, uint32_t(std::lround(float(columns) * shownH / shownW)));
    const bool shaded = in.shading && in.shadingWidth > 1 && in.shadingHeight > 1;
    for (uint32_t j = 0; j < rows; ++j) {
        const float v = (float(j) + 0.5f) / float(rows), fy = in.area[1] + v * areaH;
        const uint32_t y = std::min(uint32_t(fy * float(in.height)), in.height - cell) / cell * cell;
        const auto* row0 = reinterpret_cast<const uint16_t*>(in.base + size_t(y) * in.rowBytes);
        const auto* row1 = reinterpret_cast<const uint16_t*>(in.base + size_t(y + block) * in.rowBytes);
        for (uint32_t i = 0; i < columns; ++i) {
            const float u = (float(i) + 0.5f) / float(columns), fx = in.area[0] + u * areaW;
            const uint32_t x = std::min(uint32_t(fx * float(in.width)), in.width - cell) / cell * cell;
            const uint16_t raw[4] = {row0[x], row0[x + block], row1[x], row1[x + block]};
            const float* gains = nullptr;
            if (shaded) {
                const auto sx = uint32_t(std::lround(fx * float(in.shadingWidth - 1u)));
                const auto sy = uint32_t(std::lround(fy * float(in.shadingHeight - 1u)));
                gains = in.shading + (size_t(std::min(sy, in.shadingHeight - 1u)) * in.shadingWidth +
                                      std::min(sx, in.shadingWidth - 1u)) * 4u;
            }
            float ch[4]{};
            for (uint32_t s = 0; s < 4; ++s) {
                const uint32_t c = site[s];
                const float range = std::max(1.0f, in.white - in.black[c]);
                ch[c] = std::clamp((float(raw[s]) - in.black[c]) / range, 0.0f, 1.0f) * (in.beforeWb ? 1.0f : in.wb[c]) * (gains ? gains[c] : 1.0f);
            }
            const float rgb[3] = {ch[0], 0.5f * (ch[1] + ch[2]), ch[3]};
            float luma = 0.0f, peak = 0.0f;
            for (size_t c = 0; c < 3; ++c) {
                luma += in.lumaRow[c] * rgb[c];
                if (ceiling[c] > 0.0f) peak = std::max(peak, rgb[c] / ceiling[c]);
            }
            const bool clipped = out.clipLuma > 0.0f && luma >= out.clipLuma;
            const float frameLuma = clipped ? out.clipLuma : luma;
            const float frameLog =
                frameLuma > 0.0f ? (std::log2(frameLuma) - is::kSceneFrameLogMinEv) * is::kSceneFrameLogScale : 0.0f;
            auto& d = out.data;
            d.frameLogSum += uint32_t(std::clamp(frameLog + 0.5f, 0.0f, float(is::kSceneFrameLogMax)));
            ++d.frameSamples;
            const uint32_t lumaBin = clipped ? is::kSceneExposureBins - 1u : bin(luma);
            if (set(in.focus) && inside(in.focus, fx, fy)) {
                ++d.focusBins[lumaBin];
                ++d.focusSamples;
            }
            uint32_t w = 1;
            if (set(in.spot)) {
                if (!inside(in.spot, fx, fy)) continue;
            } else if (in.weighting == 1u) {
                const float half = 0.5f * std::min(shownW, shownH);
                const float dx = (u - 0.5f) * shownW / half, dy = (v - 0.5f) * shownH / half;
                w = 1u + uint32_t(31.0f * std::exp(-4.5f * (dx * dx + dy * dy)));
            } else if (in.weighting != 2u) {
                w = u >= 0.25f && u < 0.75f && v >= 0.25f && v < 0.75f ? 3u : 1u;
            }
            d.weightedBins[lumaBin] += w;
            d.channelBins[peak >= is::kSceneChannelClip ? is::kSceneExposureBins - 1u : bin(peak)] += w;
            d.totalWeight += w;
            ++d.sampleCount;
            if (clipped) d.clippedWeight += w;
        }
    }
    return out;
}

}  // namespace rawrcam::camera
