#pragma once
// Screen fit: the step that ends every tonemap except RAWR NTRL, AgX and Film. It brings a
// display-linear colour into the screen's gamut by lowering chroma at constant hue and luminance, never by
// clipping channels.
//
// It is darktable's own gamut mapping as filmic rgb runs it (src/iop/filmicrgb.c gamut_mapping with
// use_output_profile, saturation 0: luminance clipped to [display black, display white], filmic_desaturate_v4,
// gamut_check_Yrg, gamut_check_RGB in the output profile), with the pixel as both filmic's "original" and its
// "final" colour, display black 0 and display white 1 (screen white). Ours: running it after tonemaps other than
// filmic (darktable runs it only inside filmic; for the others it clips per channel in its output module).
// Reference: darktable 2dfd6bb7; the helpers are GamutMapping.h. GPU twin: shaders/tonemappers/screen_fit.glsl.
#include "tonemap/color/ColorSpace.h"
#include "tonemap/tonemappers/GamutMapping.h"

namespace tonemap::tonemappers::screenfit {

enum class Output : uint32_t { SRgb = 0, DisplayP3 = 1 };

struct Compiled {
    gamut::RgbLms work;    // linear Rec.2020 (darktable's work profile) <-> CIE 2006 LMS
    gamut::RgbLms output;  // output profile (darktable's built-in sRGB / Display P3) <-> CIE 2006 LMS
    float white = 1.0f;    // display white
};
Compiled compile(Output output, float displayWhite = 1.0f);

// Display-linear Rec.2020 -> linear output RGB in [0, white].
color::Vec3 fit(const Compiled& c, color::Vec3 rec2020);
// The same, converted back to linear Rec.2020 as darktable's gamut_mapping returns it (for verification).
color::Vec3 fitWork(const Compiled& c, color::Vec3 rec2020);

// std140/std430 image of the shader's RawrScreenFit (one output profile).
struct ScreenFitGpu {
    float workToLms[16];  // column-major mat4, upper-left 3x3
    float lmsToOut[16];
    float outToLms[16];
    float config[4];  // display white, unused x3
};
static_assert(sizeof(ScreenFitGpu) == 208, "std140 layout");
ScreenFitGpu packGpu(const Compiled& c);

}  // namespace tonemap::tonemappers::screenfit
