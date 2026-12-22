#pragma once
// darktable "sigmoid" tone mapper: CPU reference of the per-pixel render (sigmoid.glsl evaluates the same
// compiled parameters on the GPU; the look engine bakes this function into its render table).
//
// Reference: darktable commit 2dfd6bb7ca5f36bd78755192a71b6a07188ac552, src/iop/sigmoid.c
// (_generalized_loglogistic_sigmoid, _compute_curve, commit_params, _calculate_adjusted_primaries,
// _desaturate_negative_values, _pixel_channel_order, process_loglogistic_rgb_ratio, _preserve_hue_and_energy,
// process_loglogistic_per_channel, init_presets), src/common/custom_primaries.c (dt_rotate_and_scale_primary),
// src/common/colorspaces.c (dt_make_transposed_matrices_from_primaries_and_whitepoint). Verified against that
// code compiled unchanged.
//
// Colour space: scene-linear Rec.2020 in, display-linear Rec.2020 out (darktable's default working profile,
// "linear Rec2020 RGB"). Base primaries are always that profile, so darktable's "working profile" and "Rec2020"
// base primaries are the same here (darktable's own Rec2020 base differs from its work profile only by float
// rounding of identical matrices). The output is not fitted to the screen gamut; the caller does that.
// darktable quirk kept: its work-profile red primary is shifted by an XYZ clamp (Sigmoid.cpp workProfile()), so
// the per-channel path is not exactly neutral to hue even with zero attenuation and rotation.
//
// Precision: float, in darktable's operation order. The curve fit (_compute_curve) takes its slopes by finite
// differences with a 1e-6 step in float, so its result depends on powf rounding; it is kept as darktable has it.
// Not ported: "follow output peak" (white target x HDR headroom; the caller passes the white target it wants).
#include <array>
#include <cstdint>

#include "tonemap/color/ColorSpace.h"

namespace tonemap::tonemappers::sigmoid {

enum class Method : uint32_t { PerChannel = 0, RgbRatio = 1 };

// dt_iop_sigmoid_params_t, darktable units and $DEFAULTs ("scene-referred default").
// Ranges: contrast 0.1..10, skew -1..1, whiteTarget 20..1600 (%), blackTarget 0..15 (%),
// huePreservation 0..100 (%), inset 0..0.99, rotation -0.4..0.4 (radians), purity 0..1.
struct Params {
    float contrast = 1.5f;          // middle_grey_contrast
    float skew = 0.0f;              // contrast_skewness
    float whiteTarget = 100.0f;     // display_white_target
    float blackTarget = 0.0152f;    // display_black_target
    Method method = Method::PerChannel;
    float huePreservation = 100.0f;
    std::array<float, 3> inset{0.0f, 0.0f, 0.0f};     // red, green, blue attenuation
    std::array<float, 3> rotation{0.0f, 0.0f, 0.0f};  // red, green, blue rotation
    float purity = 0.0f;                              // recover purity
};

enum class Preset : uint32_t { Default = 0, NeutralGray = 1, Aces100NitLike = 2, Reinhard = 3, Smooth = 4 };
inline constexpr uint32_t kPresetCount = 5;
// darktable init_presets() (each preset starts from the previous one there; spelled out in full here).
Params preset(Preset p);

bool valid(const Params& p) noexcept;

// commit_params() + _calculate_adjusted_primaries(): what process() reads.
struct Compiled {
    float whiteTarget, blackTarget;               // display linear, 1 = 100 %
    float paperExposure, filmFog, filmPower, paperPower;
    float huePreservation;                        // 0..1
    Method method;
    color::Mat3 baseToRendering;                  // row-major, out = M * v (per channel only)
    color::Mat3 renderingToBase;
};
Compiled compile(const Params& p);

// One pixel: scene-linear Rec.2020 -> display-linear Rec.2020 (process()).
color::Vec3 render(const Compiled& c, color::Vec3 rec2020);

// std140 twin of sigmoid.glsl RawrSigmoid (160 bytes).
struct SigmoidGpu {
    float curve[4];               // white target, paper exposure, film fog, film power
    float config[4];              // paper power, black target, hue preservation, method
    float baseToRendering[16];    // column-major mat4, upper-left mat3
    float renderingToBase[16];
};
static_assert(sizeof(SigmoidGpu) == 160, "std140 layout");
SigmoidGpu packGpu(const Compiled& c);

// The curve alone (_generalized_loglogistic_sigmoid with the compiled parameters), for curve plots.
float curve(const Compiled& c, float sceneLinear);

}  // namespace tonemap::tonemappers::sigmoid
