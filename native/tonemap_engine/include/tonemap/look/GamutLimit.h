#pragma once
// Scene colour limit: darktable colour calibration gamut handling. Runs after camera colour and again after
// grading so no grading tool hands impossible colours to the tonemap.
//
// Port of darktable src/iop/channelmixerrgb.c (master 2dfd6bb7ca5f36bd78755192a71b6a07188ac552): the
// per-pixel loop of _loop_switch() with adaptation "none (bypass)" (DT_ADAPTATION_RGB) and an identity channel
// mix, i.e. only the module's gamut handling: params "gamut compression" ($DEFAULT 1, commit_params:
// d->gamut = 1 / p->gamut) and "clip negative RGB from gamut" ($DEFAULT TRUE).
//   max(in, clip ? 0 : -FLT_MAX) -> XYZ (D50) -> clip -> _gamut_mapping() -> RGB -> clip -> _luma_chroma
//   (neutral: only rescales pixels with |RGB| < 2^-16 up to that norm) -> clip -> XYZ -> clip -> RGB -> clip
// "clip" = fmaxf(v, 0), which also turns NaN into 0.
// _gamut_mapping(): in CIE 1976 u'v', move the chromaticity toward the D50 white by Y * |delta|^2 (to the
// power 1 / gamut compression), never past the white; clip x, y >= 0; sanitise x + y < 1
// (src/common/colorspaces_inline_conversions.h for xyY / uvY). Working profile = darktable linear Rec2020
// (look::workingRgbToXyzD50()); its white (1, 1, 1) maps to D50, so "toward D50" = toward the white.
// Note: like darktable, the pull depends on absolute brightness Y, so it runs after exposure.

#include "tonemap/look/ColorBalanceRgb.h"

namespace tonemap::look::gamutlimit {

struct Params {
    bool on = false;     // off by default (tonemappers have their own gamut step); isNeutral() == !on; prepare()/apply() ignore it
    double gamut = 1;    // gamut compression 0..12 (soft max 4); 0 = off
    bool clip = true;    // clip negative RGB / XYZ
};

struct Prepared {
    double c = 1;  // 1 / gamut (0 when gamut == 0)
    bool clip = true;
    Mat3d in{};   // working RGB -> XYZ D50
    Mat3d out{};  // XYZ D50 -> working RGB
};

bool isNeutral(const Params& params);
Prepared prepare(const Params& params);
// Rec.2020 scene-linear D65 in/out. Thread-safe, no allocation.
Vec3d apply(const Vec3d& rgb, const Prepared& prepared);
color::Vec3 apply(color::Vec3 rgb, const Prepared& prepared);

}  // namespace tonemap::look::gamutlimit
