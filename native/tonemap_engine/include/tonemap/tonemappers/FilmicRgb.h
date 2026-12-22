#pragma once
// darktable "filmic rgb" tone mapper, colour science v7 (2023, DT_FILMIC_COLORSCIENCE_V5) with spline v3: CPU
// reference of the per-pixel render (filmic.glsl evaluates the same compiled parameters on the GPU).
//
// Reference: darktable commit 2dfd6bb7ca5f36bd78755192a71b6a07188ac552, src/iop/filmicrgb.c
// (dt_iop_filmicrgb_params_t, reload_defaults, _compute_output_power, dt_iop_filmic_rgb_compute_spline,
// commit_params, log_tonemapping_v2, exp_tonemapping_v2, filmic_spline, filmic_desaturate_v4, gamut_check_RGB,
// gamut_mapping, filmic_v4_prepare_matrices, norm_tone_mapping_v4, RGB_tone_mapping_v4, filmic_v5),
// src/iop/gaussian_elimination.h (gauss_solve), src/common/gamut_mapping.h (GamutMapping.h). Verified against that
// code compiled unchanged.
//
// Colour space: scene-linear Rec.2020 in (darktable's working profile), display-linear Rec.2020 out, already
// fitted at constant hue into the output profile (sRGB, Display P3 or Adobe RGB, darktable's built-in matrix
// profiles) between display black and white: filmic v7 does its own screen fit.
// Not ported: highlight reconstruction (a spatial filter, off by default), colour science v3-v6 and splines
// v1-v2 (legacy), the "preserve chrominance" choice (v7 ignores it), the security factor and auto-tuners (GUI).
// Precision: float in darktable's operation order; spline solve in double as darktable; exact powf / log2f
// (darktable's release build swaps a polynomial pow into RGB_tone_mapping_v4).
#include <array>
#include <cstdint>

#include "tonemap/color/ColorSpace.h"
#include "tonemap/tonemappers/GamutMapping.h"

namespace tonemap::tonemappers::filmic {

enum class Curve : uint32_t { Hard = 0, Soft = 1, Safe = 2 };  // POLY_4, POLY_3, RATIONAL
enum class Output : uint32_t { SRgb = 0, DisplayP3 = 1, AdobeRgb = 2 };

// dt_iop_filmicrgb_params_t in darktable units. Defaults: the $DEFAULTs as darktable's reload_defaults() sets them
// for a raw in the scene-referred workflow with no exposure bias (black -8 + 0.5 * 0.7, white 4 + 0.8 * 0.7, the
// hardness from _compute_output_power()). Ranges: whitePointSource 0.1..16 EV, blackPointSource -16..-0.1 EV,
// greyPointSource 0..100 %, greyPointTarget 1..50 %, blackPointTarget 0..20 %, whitePointTarget 0..1600 %,
// outputPower 1..10, latitude 0.01..99 %, contrast 0..5, saturation -200..200 %, balance -50..50 %.
struct Params {
    float greyPointSource = 18.45f;
    float blackPointSource = -8.0f + 0.5f * 0.7f;
    float whitePointSource = 4.0f + 0.8f * 0.7f;
    float greyPointTarget = 18.45f;
    float blackPointTarget = 0.01517634f;
    float whitePointTarget = 100.0f;
    float outputPower = 4.0f;  // hardness; replaced by autoOutputPower() when autoHardness
    float latitude = 0.01f;
    float contrast = 1.0f;
    float saturation = 0.0f;  // extreme luminance saturation
    float balance = 0.0f;     // shadows <-> highlights balance
    bool autoHardness = true;
    bool customGrey = false;
    Curve shadows = Curve::Hard;
    Curve highlights = Curve::Hard;
};

// _compute_output_power (darktable applies it on reload and whenever auto hardness is on)
float autoOutputPower(const Params& p);

bool valid(const Params& p) noexcept;

struct Spline {
    float M1[3], M2[3], M3[3], M4[3], M5[3];  // toe, shoulder, latitude
    float latitudeMin, latitudeMax;
    float x[5], y[5];
    Curve type[2];
};

struct Compiled {
    float greySource, blackSource, dynamicRange, outputPower, saturation;
    float displayBlack, displayWhite;  // spline y[0], y[4] to the output power
    float normMin, normMax;
    Spline spline;
    gamut::RgbLms work;    // working profile <-> CIE 2006 LMS
    gamut::RgbLms output;  // output profile <-> CIE 2006 LMS
};
Compiled compile(const Params& p, Output output = Output::SRgb);

// std140 twin of filmic.glsl RawrFilmic (368 bytes).
struct FilmicGpu {
    float log[4], display[4], toe[4], shoulder[4], extra[4], latitude[4];
    uint32_t type[4];
    float workToLms[16], lmsToWork[16], outputToLms[16], lmsToOutput[16];  // column-major mat4
};
static_assert(sizeof(FilmicGpu) == 368, "std140 layout");
FilmicGpu packGpu(const Compiled& c);

// One pixel: scene-linear Rec.2020 -> display-linear Rec.2020, inside the output gamut (filmic_v5).
color::Vec3 render(const Compiled& c, color::Vec3 rec2020);

// The tone curve for greys before the gamut step (log encoding, spline, hardness), for curve plots.
float curve(const Compiled& c, float sceneLinear);

}  // namespace tonemap::tonemappers::filmic
