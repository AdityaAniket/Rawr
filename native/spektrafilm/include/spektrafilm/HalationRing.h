// Rawr 17U fork: the halo of a film with no anti-halation layer (CineStill 800T).
//
// Light the emulsion scatters into the film base comes back off the base's rear face - all of it past the critical
// angle - and exposes the emulsion again from behind: around a small light, a disc with a brighter rim, red reaching
// much further than green. The model and its numbers are LlEeOo-Z's, from FilmWeave / Spektra-DavinciOFX-Win
// (engine/src/core/halation_psf.hpp, GPL-3.0-or-later): four Gaussians per layer with signed weights that sum to 1,
// in units of the base's thickness, fitted there to the integral of that reflection. From this fork: it is drawn on a
// picture reduced 2, 4 or 8 times (all of it is blur far wider than a pixel), the reduction itself stands in for the
// narrowest Gaussian, the two wide ones start from the second one's result with wide steps, and green's very faint
// fourth one (0.9 % of it) takes red's width.
// SpektraHalation.comp repeats these numbers (tests/native/film_halation_ring_test.cpp compares them).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace spektrafilm_native::ring {

inline constexpr int kComponents = 4;
inline constexpr float kSigmaOverBase[kComponents][3] = {
    {0.184586f, 0.178469f, 0.170237f},
    {1.121207f, 1.000078f, 0.546805f},
    {1.651048f, 1.581389f, 0.808738f},
    {4.677567f, 4.677567f, 1.340598f},
};
inline constexpr float kWeight[kComponents][3] = {
    {0.041510f, 0.106789f, 0.202791f},
    {-0.500000f, -0.500000f, 0.156578f},
    {1.034500f, 1.384389f, -0.500000f},
    {0.423990f, 0.008822f, 1.140631f},
};
// The component whose blurred picture the wider ones start from.
inline constexpr int kFirstStage = 1;
// The step of the wide ones, in base thicknesses (the first stage has already removed anything finer).
inline constexpr float kWideStepOverBase = 0.9f;
// A 35 mm acetate base, as measured on CineStill scans there.
inline constexpr float kBaseThicknessUm = 120.0f;
// The halo's total per layer, over the layer's own exposure (the film profile carries them as its halation strength).
inline constexpr float kStrength[3] = {0.30f, 0.03f, 0.003f};

struct Geometry {
    float basePx = 0.0f;               // the base's thickness in pixels
    std::uint32_t scale = 2;           // pixels a side to a cell of the reduced picture
    std::uint32_t reach[kComponents];  // samples to each side, in cells (0: the reduction itself)
    std::uint32_t wideCap = 0;         // most the two wide ones may reach, in cells
    // From a pixel to the furthest one its halo reads: the blurs, the reading between cells and the cells' own size.
    std::uint32_t reachPx() const noexcept {
        return (reach[kFirstStage] + std::max(reach[2], reach[3]) + 2u) * scale;
    }
};

// What averaging over a cell and reading back between cells blur by themselves, as a variance in pixels.
inline float reductionVariance(std::uint32_t scale) noexcept {
    const float s = static_cast<float>(scale);
    return (s * s - 1.0f) / 12.0f + s * s / 6.0f;
}

// The sigma one stage has left to blur, in cells.
inline float stageSigma(int component, int channel, float basePx, std::uint32_t scale) noexcept {
    const float s = kSigmaOverBase[component][channel] * basePx;
    const float first = kSigmaOverBase[kFirstStage][channel] * basePx;
    const float before = component <= kFirstStage ? reductionVariance(scale) : first * first;
    return std::sqrt(std::max(s * s - before, 0.0f)) / static_cast<float>(scale);
}

inline int wideStep(float basePx, std::uint32_t scale) noexcept {
    return std::max(static_cast<int>(std::floor(kWideStepOverBase * basePx / static_cast<float>(scale) + 0.5f)), 1);
}

// Room a photo's tiles keep around them for this halo: up to 12 MP one share of the others' 256 px, above that two.
inline std::uint32_t overlap(std::uint32_t longEdgePx) noexcept { return longEdgePx <= 4200u ? 256u : 512u; }

// `scatterReach`: what the emulsion scatter, which runs before, already takes of that room.
inline Geometry geometry(float pixelSizeUm, float scale, std::uint32_t longEdgePx, std::uint32_t scatterReach) noexcept {
    Geometry g{};
    g.basePx = kBaseThicknessUm * std::max(scale, 0.0f) / std::max(pixelSizeUm, 1.0e-6f);
    g.scale = g.basePx >= 24.0f ? 8u : g.basePx >= 10.0f ? 4u : 2u;  // 50 MP, 12 and 24 MP, the viewfinder
    const std::uint32_t room = overlap(longEdgePx) - std::min(overlap(longEdgePx) / 2u, scatterReach + 8u);
    const std::uint32_t cells = room / g.scale - 2u;
    for (int c = kFirstStage; c < kComponents; ++c) {
        float sigma = 0.0f;
        for (int k = 0; k < 3; ++k) sigma = std::max(sigma, stageSigma(c, k, g.basePx, g.scale));
        const auto radius = static_cast<std::uint32_t>(std::min(std::ceil(3.0f * sigma), 4096.0f));
        g.reach[c] = std::min(radius, c == kFirstStage ? cells / 3u : g.wideCap);
        if (c == kFirstStage) g.wideCap = cells - g.reach[c];
    }
    return g;
}

// How many cells the reduced picture of a tile has, for a tile that starts at `origin` in the whole photo. Counted
// from the photo's own corner (the first one is origin / scale), so that tiles share their cells.
inline std::uint32_t cellCount(std::uint32_t origin, std::uint32_t size, std::uint32_t scale) noexcept {
    return (origin + size - 1u) / scale - origin / scale + 1u;
}

}  // namespace spektrafilm_native::ring
