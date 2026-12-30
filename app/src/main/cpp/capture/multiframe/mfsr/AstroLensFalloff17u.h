#pragma once
#include <array>
#include <cstdint>
// Rawr 17U fork: how the 17 Ultra's 1x (12 MP) darkens away from the middle of its RAW, for ASTRO's even dark sky
// (astro_stack Config::lookFalloff). Measured on the night sky itself, in four ASTRO stacks (Paulo, Dec 25, full moon):
// the shape they share once each one's own slope is taken off; it predicts a photo left out of it to about 2%. The
// lens' share of the light, 1 in the middle, corner-aligned over the sensor's frame.
namespace rawrcam::capture::multiframe {
// The dark sky's level (share of white less black, before the exposure below) and the JPEG's exposure: tried on six ASTRO
// photos (moon, no moon, dawn, lamps) against the stock camera's viewfinder on the beach of Dec 27, 23:47: about 3,5,13 of 255.
inline constexpr float kAstroSkyLevel17u = 0.0189f, kAstroNightEv17u = -1.3f;
inline constexpr std::uint32_t kAstroFalloff17uCols = 17, kAstroFalloff17uRows = 13;
inline constexpr std::array<float, 17 * 13> kAstroFalloff17u{
    0.292f, 0.332f, 0.358f, 0.388f, 0.412f, 0.435f, 0.454f, 0.477f, 0.492f, 0.494f, 0.494f, 0.482f, 0.465f, 0.440f, 0.395f, 0.344f, 0.290f,
    0.349f, 0.391f, 0.427f, 0.462f, 0.499f, 0.529f, 0.551f, 0.572f, 0.582f, 0.580f, 0.573f, 0.555f, 0.530f, 0.504f, 0.462f, 0.412f, 0.359f,
    0.408f, 0.450f, 0.494f, 0.538f, 0.585f, 0.626f, 0.654f, 0.673f, 0.679f, 0.671f, 0.656f, 0.630f, 0.596f, 0.565f, 0.525f, 0.477f, 0.424f,
    0.464f, 0.511f, 0.560f, 0.612f, 0.668f, 0.716f, 0.748f, 0.768f, 0.772f, 0.757f, 0.733f, 0.700f, 0.658f, 0.620f, 0.581f, 0.536f, 0.478f,
    0.511f, 0.563f, 0.618f, 0.677f, 0.740f, 0.792f, 0.833f, 0.863f, 0.867f, 0.839f, 0.795f, 0.752f, 0.708f, 0.662f, 0.618f, 0.573f, 0.509f,
    0.541f, 0.599f, 0.659f, 0.723f, 0.791f, 0.847f, 0.904f, 0.950f, 0.957f, 0.912f, 0.847f, 0.789f, 0.740f, 0.686f, 0.638f, 0.591f, 0.523f,
    0.551f, 0.611f, 0.671f, 0.743f, 0.811f, 0.871f, 0.937f, 0.992f, 1.000f, 0.949f, 0.874f, 0.805f, 0.751f, 0.694f, 0.644f, 0.596f, 0.527f,
    0.537f, 0.591f, 0.658f, 0.731f, 0.798f, 0.856f, 0.916f, 0.961f, 0.964f, 0.920f, 0.856f, 0.790f, 0.738f, 0.682f, 0.634f, 0.586f, 0.518f,
    0.500f, 0.558f, 0.622f, 0.689f, 0.753f, 0.805f, 0.848f, 0.874f, 0.873f, 0.845f, 0.801f, 0.748f, 0.704f, 0.651f, 0.607f, 0.563f, 0.498f,
    0.460f, 0.513f, 0.569f, 0.626f, 0.682f, 0.730f, 0.762f, 0.777f, 0.775f, 0.758f, 0.727f, 0.687f, 0.650f, 0.603f, 0.567f, 0.524f, 0.467f,
    0.410f, 0.458f, 0.504f, 0.552f, 0.599f, 0.640f, 0.670f, 0.683f, 0.679f, 0.665f, 0.639f, 0.610f, 0.582f, 0.547f, 0.517f, 0.473f, 0.419f,
    0.352f, 0.397f, 0.437f, 0.476f, 0.513f, 0.545f, 0.570f, 0.582f, 0.578f, 0.566f, 0.547f, 0.527f, 0.509f, 0.486f, 0.463f, 0.417f, 0.361f,
    0.285f, 0.330f, 0.371f, 0.403f, 0.432f, 0.457f, 0.475f, 0.480f, 0.478f, 0.472f, 0.460f, 0.447f, 0.436f, 0.426f, 0.408f, 0.358f, 0.299f};
}  // namespace rawrcam::capture::multiframe
