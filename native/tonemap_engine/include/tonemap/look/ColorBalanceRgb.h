#pragma once
// darktable "color balance rgb" (colorbalancergb), full per-pixel process(), for the CPU look LUT bake.
//
// Same maths, constants and operation order as darktable, plus identity fast paths; verified against an
// independent port of process() by tests/look/test_colorbalance_gamutlimit.cpp.
//
// Reference: darktable commit 2dfd6bb7ca5f36bd78755192a71b6a07188ac552 (master, fetched 2026-12-18), files:
//   src/iop/colorbalancergb.c: dt_iop_colorbalancergb_params_t (ranges/defaults), commit_params()
//     (wheel vectors, weights, fulcrums), opacity_masks(), process() (per-pixel maths), gui_init()
//     (soft ranges, tooltips);
//   src/common/colorspaces_inline_conversions.h (Yrg / grading RGB / dt UCS 22 conversions),
//   src/common/darktable_ucs_22_helpers.h (gamut LUT, soft_clip), src/common/chromatic_adaptation.h,
//   src/common/colorspaces.c (linear Rec2020 working profile).
//
// Controls: 4-way colour wheels (global offset, shadows lift, highlights gain, mid-tones power; each as
// luminance + hue + chroma), hue shift, linear chroma + vibrance (global and per luminance range), contrast
// around a grey fulcrum, perceptual saturation / brilliance (global and per range), luminance-mask shaping
// (shadows / highlights fall-off, mask grey fulcrum, white fulcrum).
//
// Saturation formula: darktable UCS (2022) (params v5 `saturation_formula` $DEFAULT 1); the legacy JzAzBz
// branch is not ported. Grading-RGB power: exact pow (darktable release builds use a ~1e-3 polynomial).
// Known deviation: grey_fulcrum = 0 (allowed by darktable's $MIN) with contrast 0 makes darktable output black
// (0 * powf(inf, 0)); the port skips contrast 0 and passes the pixel. UIs keep the grey fulcrum above 0.
//
// Colour space: scene-linear Rec.2020 D65 in and out (darktable's built-in "linear Rec2020 RGB" working
// profile: lcms cmsCreateRGBProfile, D65 white xy 0.31271/0.32902, Bradford-adapted to D50; matrices
// stored as float like darktable). Computation is in double.
//
// Note: even with every control at its default the module is not a strict no-op (as in darktable when the
// module is enabled): negatives are clipped, chroma is clipped to the Yrg/LMS triangle, the UCS saturation
// step soft-compresses colours with a very high chroma/brightness ratio, and saturation is soft-clipped to
// the working (Rec2020) gamut boundary. isNeutral() lets callers skip the module at defaults.

#include <array>

#include "tonemap/color/ColorSpace.h"

namespace tonemap::look {

using Vec3d = std::array<double, 3>;
using Mat3d = std::array<std::array<double, 3>, 3>;  // row-major, out = M * v

// darktable's linear Rec2020 working profile (RGB <-> XYZ D50), float-rounded like darktable's
// work_profile->matrix_in / matrix_out. Shared with GamutLimit.
const Mat3d& workingRgbToXyzD50();
const Mat3d& workingXyzD50ToRgb();

// darktable's built-in matrix profiles (src/common/colorspaces.c: lcms cmsCreateRGBProfile from the D65xyY white
// and the *_Primaries tables, Bradford-adapted to D50), float-rounded like profile->matrix_in / matrix_out.
// LinRec2020 is the working profile above.
enum class DtProfile { LinRec2020, SRgb, DisplayP3, AdobeRgb };
struct DtProfileMatrices {
    Mat3d rgbToXyzD50, xyzD50ToRgb;
};
const DtProfileMatrices& darktableProfile(DtProfile p);

namespace colorbalance {

// dt_iop_colorbalancergb_params_t $DEFAULT values. Hues in degrees, GUI convention (red at 0);
// luminance / chroma / per-range values are the raw params (darktable shows them x100).
// Ranges ($MIN..$MAX, soft range in brackets where darktable sets one):
//   hue_angle -180..180; vibrance, contrast, chroma_global -1..1 [-0.5..0.5];
//   saturation_global, brilliance_global -1..1;
//   global_Y -1..1 [-0.05..0.05], global_C 0..1 [0..0.01];
//   shadows_Y -1..1, shadows_C 0..1 [0..0.5];
//   midtones_Y -1..1 [-0.25..0.25], midtones_C 0..1 [0..0.1];
//   highlights_Y -1..1 [-0.5..0.5], highlights_C 0..1 [0..0.2]; every *_H 0..360;
//   chroma_ / saturation_ / brilliance_ {shadows, midtones, highlights} -1..1;
//   shadows_weight, highlights_weight 0..3; mask_grey_fulcrum 0..1;
//   white_fulcrum -16..16 EV [-2..2]; grey_fulcrum 0..1 [0.1..0.5].
struct Params {
    // global
    double hue_angle = 0;
    double vibrance = 0;
    double contrast = 0;
    double chroma_global = 0;
    double saturation_global = 0;
    double brilliance_global = 0;
    double global_Y = 0, global_C = 0, global_H = 0;  // global offset wheel
    // 4-way wheels
    double shadows_Y = 0, shadows_C = 0, shadows_H = 0;           // shadows lift
    double midtones_Y = 0, midtones_C = 0, midtones_H = 0;        // power
    double highlights_Y = 0, highlights_C = 0, highlights_H = 0;  // highlights gain
    // per luminance range
    double chroma_shadows = 0, chroma_midtones = 0, chroma_highlights = 0;
    double saturation_shadows = 0, saturation_midtones = 0, saturation_highlights = 0;
    double brilliance_shadows = 0, brilliance_midtones = 0, brilliance_highlights = 0;
    // masks / thresholds
    double shadows_weight = 1;
    double highlights_weight = 1;
    double mask_grey_fulcrum = 0.1845;
    double white_fulcrum = 0;  // EV; also sets the dt UCS white: L_white = L*(2^white_fulcrum)
    double grey_fulcrum = 0.1845;  // contrast fulcrum
};

// commit_params() output plus fast-path flags; plain data, copyable, no heap.
struct Prepared {
    double chroma = 0, vib = 0, vibAbs = 0, satA = 1, brilB = 1, Lw = 1;
    Vec3d chromaR{}, satR{}, brilR{};  // per range: shadows, mid-tones, highlights
    double satG = 0, brilG = 0;
    Vec3d global{}, shadows{}, highlights{}, midtones{};
    double midtonesY = 1, wf = 1, sw = 4, hw = 4, mw = 8, mgf = 0, contrast = 1, grey = 0.1845;
    double hcos = 1, hsin = 0;
    bool slope = false, offset = false, power = false, powerY = false, contrastOn = false;
    bool rgbOps = false, yOps = false, masks = false, hue = false;
    Mat3d inM{};   // working RGB -> CIE 2006 LMS D65
    Mat3d outM{};  // XYZ D65 -> working RGB
    const double* gamutLut = nullptr;  // 512 entries, process-lifetime static
};

// True when every control equals its default (the module is then the near-identity described above).
bool isNeutral(const Params& params);
Prepared prepare(const Params& params);
// Rec.2020 scene-linear D65 in/out. Thread-safe, no allocation.
Vec3d apply(const Vec3d& rgb, const Prepared& prepared);
color::Vec3 apply(color::Vec3 rgb, const Prepared& prepared);

}  // namespace colorbalance
}  // namespace tonemap::look
