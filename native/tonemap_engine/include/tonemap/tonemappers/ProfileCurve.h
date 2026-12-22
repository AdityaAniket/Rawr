#pragma once
// "Profile curve" tonemap: the whole render the way Adobe's public DNG SDK renders a scene-referred DNG, with the
// camera profile's tone curve (DCP ProfileToneCurve) or, without one, the SDK's default ACR3 curve. CPU reference
// of the per-pixel render; profilecurve.glsl runs the same maths on the GPU.
//
// Reference: DNG SDK 1.4 (Android external/dng_sdk, android-9.0.0_r22):
//   dng_render.cpp: dng_render::dng_render (default shadows 5, profile tone curve -> dng_tone_curve::Solve ->
//     dng_spline_solver, else dng_tone_curve_acr3_default), dng_render_task::Start (exposure ramp, exposure tone
//     concatenated with the tone curve, ProPhoto <-> final space matrices), dng_render_task::ProcessArea;
//     dng_function_exposure_ramp, dng_function_exposure_tone, dng_tone_curve_acr3_default::Evaluate.
//   dng_1d_table.cpp/.h (4096 + 1 entries, real32, linear interpolation), dng_1d_function.cpp (concatenate),
//   dng_spline.cpp, dng_tone_curve.cpp (IsValid), dng_reference.cpp (RefBaselineABCtoRGB, RefBaseline1DTable,
//   RefBaselineRGBTone, RefBaselineRGBtoRGB), dng_color_space.cpp (SetMatrixToPCS, dng_space_ProPhoto),
//   dng_color_spec.cpp (MapWhiteMatrix), dng_matrix.cpp (Invert3by3), dng_xy_coord.cpp (XYtoXYZ, PCStoXY).
// Verified against that code compiled unchanged.
//
// Order (ProcessArea): linear ProPhoto pinned to [0, 1] -> exposure ramp per channel -> RGB tone (curve on the
// largest and smallest channel, the middle one interpolated: hue kept) -> final space, pinned to [0, 1].
// The profile's Look table sits between the ramp and the tone curve in the SDK; in rawr it belongs to camera
// colour (plan), so it runs before this tonemap.
//
// Ours (flagged): the SDK takes raw normalised so the sensor clips at 1 and has no mid-grey. Our input is
// scene-linear Rec.2020 with mid-grey 0.18 and no upper limit, so it is scaled by kInputScale = 1/sqrt(2)
// (ISO 12232 saturation-based exposure: 18 % grey metered at 0.18/sqrt(2) of clip) before the SDK maths, and
// there is no per-channel camera clip (highlights were handled upstream). The "camera" space is Rec.2020 and the
// final space is Rec.2020, both built the way the SDK builds its spaces (primaries -> XYZ, MapWhiteMatrix D65 ->
// D50, SetMatrixToPCS). Output: display-linear Rec.2020 in [0, 1]; the screen fit follows.
#include <array>
#include <cstdint>
#include <vector>

#include "tonemap/color/ColorSpace.h"

namespace tonemap::tonemappers::profilecurve {

inline constexpr double kInputScale = 0.70710678118654752440;  // 1/sqrt(2), ours (see above)
inline constexpr int kTableSize = 4096;                        // dng_1d_table::kTableSize

struct Params {
    float exposure = 0.f;  // EV: dng_render::SetExposure + TotalBaselineExposure
    float shadows = 5.f;   // dng_render::SetShadows (0 when the profile's DefaultBlackRender is None)
    // DCP ProfileToneCurve as (x, y) pairs in [0, 1], x strictly increasing. Empty or invalid (dng_tone_curve::
    // IsValid fails) -> the ACR3 default curve, as the SDK does.
    std::vector<float> toneCurve;
};

struct Compiled {
    std::vector<float> ramp;  // kTableSize + 2 entries (the last one is the guard copy)
    std::vector<float> tone;
    float toProPhoto[3][3];   // Rec.2020 (scaled by kInputScale) -> linear ProPhoto (real32, as RefBaselineABCtoRGB)
    float toFinal[3][3];      // linear ProPhoto -> Rec.2020
};
Compiled compile(const Params& p);

// One pixel: scene-linear Rec.2020 -> display-linear Rec.2020.
color::Vec3 render(const Compiled& c, color::Vec3 rec2020);

// The ACR3 default curve (dng_tone_curve_acr3_default::Evaluate), for curve plots.
double acr3(double x);

// std430 twin of profilecurve.glsl RawrProfileCurve.
struct ProfileCurveGpu {
    float toProPhoto[16];  // column-major mat4 (upper-left 3x3)
    float toFinal[16];
    float ramp[kTableSize + 2];
    float tone[kTableSize + 2];
};
static_assert(sizeof(ProfileCurveGpu) == 128 + 2 * 4 * (kTableSize + 2), "std430 layout");
void packGpu(const Compiled& c, ProfileCurveGpu& out);

}  // namespace tonemap::tonemappers::profilecurve
