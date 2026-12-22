#pragma once
// darktable "color equalizer", per-pixel path. C++ port of darktable src/iop/colorequal.c (darktable master
// 2dfd6bb7, params v4): process() (CPU, steps 1, 3, 5 with the guided filter off) + commit_params():
// _periodic_RBF_interpolate with pseudo_solve (src/iop/choleski.h), dt_UCS_22_build_gamut_LUT / lookup_gamut /
// gamut_map_HSB (src/common/darktable_ucs_22_helpers.h) and the darktable UCS 22 conversions
// (src/common/colorspaces_inline_conversions.h).
//
// Input/output: scene-linear Rec.2020 D65 (darktable's default working profile), one pixel.
//
// Colour space: darktable UCS 22 in its HSB form: hue = atan2(V*', U*'), S = C / B, B = J * (C^1.33654 + 1),
// J = L* / L*_white, L*_white = Y_to_dt_UCS_L_star(2^white_level).
// Nodes: 8 per curve, node k at 20 deg + k * 45 deg + hueShift of UCS hue (red, orange, yellow, green, cyan, blue,
// lavender, magenta). Curves around the hue circle are periodic RBF least-squares fits, sampled into 512-entry
// float tables over [-pi, pi[ and read back with linear interpolation.
// Per pixel: hue += hue_curve(h); S = max(0, S (1 + 2 (sat_curve(h) - 1)));
// B = max(0, B (1 + 8 S_in (bright_curve(h) - 1))); then S is soft-clipped to the Rec.2020 gamut boundary.
//
// Not ported (spatial): darktable's "use guided filter" (on by default there). Its parameters (threshold,
// contrast, chroma_size, param_size, use_filter) have no effect without it and are therefore not in Params.
//
// Precision: the curve tables are built in float32 with the same operation order as darktable;
// the gamut table and the per-pixel path run in double. At defaults the RBF fit ripples (down to 0.99854 between
// nodes), so the module is NOT an exact identity when applied at defaults: callers skip it when isNeutral().
#include <array>

#include "tonemap/color/ColorSpace.h"

namespace tonemap::look {

using Vec3 = color::Vec3;

namespace colorequal {

constexpr int kNodes = 8;
constexpr int kLutSize = 512;  // darktable src/common/math.h LUT_ELEM

enum Node : int { Red = 0, Orange, Yellow, Green, Cyan, Blue, Lavender, Magenta };

// dt_iop_colorequal_params_t $DEFAULTs (v4). Ranges are darktable's $MIN/$MAX.
struct Params {
    std::array<float, kNodes> hue{};  // degrees, -180..180
    std::array<float, kNodes> sat{1.f, 1.f, 1.f, 1.f, 1.f, 1.f, 1.f, 1.f};     // gain 0..2 (1 = none)
    std::array<float, kNodes> bright{1.f, 1.f, 1.f, 1.f, 1.f, 1.f, 1.f, 1.f};  // gain 0..2 (1 = none)
    float hueShift = 0.f;      // "node placement", degrees, -23..23
    float smoothingHue = 1.f;  // "hue curve", 0.05..2 (hue curve only)
    float whiteLevel = 1.f;    // EV, -2..16 (soft -2..2)
};

struct Prepared {
    std::array<float, kLutSize> lutHue{};     // radians
    std::array<float, kLutSize> lutSat{};
    std::array<float, kLutSize> lutBright{};
    std::array<double, kLutSize> gamut{};     // Rec.2020 gamut boundary, M^2 per UCS hue
    double white = 1.0;                       // L*_white
};

// True when all 24 nodes are at their defaults (darktable's module is off by default; skipping it equals that).
bool isNeutral(const Params& p);
// Builds the three curve tables (float32, darktable order) and copies the gamut table. Not real-time critical.
Prepared prepare(const Params& p);
// One pixel, scene-linear Rec.2020 D65 in and out. No allocation.
Vec3 apply(Vec3 rgb, const Prepared& prepared);

// The module's working matrices (darktable linear Rec.2020 profile with CAT16 D50<->D65, float-rounded, row-major
// out = M * v): RGB -> XYZ D65 and back. Shared with the GPU stage (shaders/look/look_stage.glsl).
const std::array<std::array<double, 3>, 3>& rgbToXyzD65();
const std::array<std::array<double, 3>, 3>& xyzD65ToRgb();

}  // namespace colorequal
}  // namespace tonemap::look
