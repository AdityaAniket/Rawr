// Rawr 17U fork: the halo of a film with no anti-halation layer (CineStill 800T).
//
// Light the emulsion scatters into the film base comes back off the base's rear face - all of it past the critical
// angle - and exposes the emulsion again from behind: around a small light, a disc with a brighter rim, red reaching
// much further than green. The model and its numbers are LlEeOo-Z's, from FilmWeave / Spektra-DavinciOFX-Win
// (engine/src/core/halation_psf.hpp, GPL-3.0-or-later): four Gaussians per layer with signed weights that sum to 1,
// in units of the base's thickness, fitted there to the integral of that reflection. From this fork: the two wide
// ones are drawn from the second one's result with wide steps (the same Gaussians, far fewer samples), and green's
// very faint fourth one (0.9 % of it) takes red's width.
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
inline constexpr float kWideStepOverBase = 0.8f;
// A 35 mm acetate base, as measured on CineStill scans there.
inline constexpr float kBaseThicknessUm = 120.0f;
// The halo's total per layer, over the layer's own exposure (the film profile carries them as its halation strength).
inline constexpr float kStrength[3] = {0.30f, 0.03f, 0.003f};

struct Geometry {
    float basePx = 0.0f;               // the base's thickness in pixels
    std::uint32_t reach[kComponents];  // samples to each side, in pixels
    std::uint32_t wideCap = 0;         // most the two wide ones may reach
};

inline float stageSigma(int component, int channel) noexcept {
    const float s = kSigmaOverBase[component][channel];
    if (component <= kFirstStage) return s;
    const float first = kSigmaOverBase[kFirstStage][channel];
    return std::sqrt(std::max(s * s - first * first, 0.0f));
}

// Room a photo's tiles keep around them for this halo: up to 12 MP one share of the others' 256 px, above that two.
inline std::uint32_t overlap(std::uint32_t longEdgePx) noexcept { return longEdgePx <= 4200u ? 256u : 512u; }

// `scatterReach`: what the emulsion scatter, which runs before, already takes of that room.
inline Geometry geometry(float pixelSizeUm, float scale, std::uint32_t longEdgePx, std::uint32_t scatterReach) noexcept {
    Geometry g{};
    g.basePx = kBaseThicknessUm * std::max(scale, 0.0f) / std::max(pixelSizeUm, 1.0e-6f);
    const std::uint32_t room = overlap(longEdgePx) - std::min(overlap(longEdgePx) / 2u, scatterReach + 8u);
    std::uint32_t used = 0;
    for (int c = 0; c < kComponents; ++c) {
        float sigma = 0.0f;
        for (int k = 0; k < 3; ++k) sigma = std::max(sigma, stageSigma(c, k));
        const auto radius = static_cast<std::uint32_t>(std::min(std::ceil(3.0f * sigma * g.basePx), 4096.0f));
        const std::uint32_t cap = c <= kFirstStage ? room / 3u : room - used;
        g.reach[c] = std::min(radius, cap);
        if (c == kFirstStage) {
            used = g.reach[c] + 1u;
            g.wideCap = room - used;
        }
    }
    return g;
}

}  // namespace spektrafilm_native::ring
