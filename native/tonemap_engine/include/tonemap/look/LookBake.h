#pragma once
// Look engine: bakes a look's colour tools into one 3D LUT (the look table) that runs in front of the render:
// RAWR NTRL's table, a Technical LUT chain, or a tonemap run in the shader (AgX, LookTonemap.h). The render
// then does the same lookups whatever the tools.
//
// Look table: DaVinci Wide Gamut / DaVinci Intermediate in. Per grid node:
//   DI decode -> linear DWG -> linear Rec.2020 (the tools' working space)
//   -> scene colour limit (A) -> colour equalizer -> colour balance -> grading curves -> scene colour limit (B)
//   -> linear DWG -> the render's input (DWG / DI for RAWR NTRL and the scene-linear tonemaps, a Technical LUT's
//      declared input otherwise), clamped to the next table's domain.
// Module order follows darktable v5 (src/common/iop_order.c v50_order: channelmixerrgb 28.5, colorequal 41.2,
// colorbalancergb 41.5, rgbcurve 42, tonemapper 45+); the second colour limit before the tonemap is ours.
// The colour equalizer is baked with the rest unless LookParams::equalizerPerPixel: its output bends within one cell
// for saturated colours, so a baked equalizer is only close (stacked with colour balance on 65^3: p99 about 4 codes
// through RAWR NTRL, a few codes of shift on skies; 129^3 would be needed for 1.3). Per pixel it is exact (the stage
// then also runs colour limit (A) in front of it, keeping darktable's order). Spatial tools (dynamic range, dehaze, local contrast) are separate passes. Exposure stays in the shader in
// front of the tables. The old tone sliders are not part of the look engine (the look, tonemap and
// controls over them replace them; the engine sends them as 0).
//
// Why two tables and not one: RAWR NTRL is a 33^3 table whose output moves up to ~36 8-bit codes per grid
// cell. Folding anything that moves colours into it on one grid misplaces those kinks (tests/look/
// test_look_bake.cpp: colour balance folded into NTRL on 65^3 errs ~12 codes, a 65^3 look table in front of it
// 0.05). The second lookup costs ~0.2 ms at 2048 x 1536 on an Adreno 840. The look table is 65^3: at 33^3
// stacked colour balance boosts reach 4.9 codes p99. A neutral look is an identity lattice in front of a DWG / DI
// table, which tetrahedral interpolation reproduces exactly, so the output is NTRL's.
// Looks without colour balance, curves and a baked equalizer skip the table: colour limit is per pixel then, so the engine
// runs the stage (colour limit A and B) on linear DWG and leaves the table, and for the scene-linear tonemaps and
// AgX the DaVinci Intermediate round trip, out (LookPixelStage.h tableSkippable / packEngineStage).
// Lattice baking with tetrahedral lookup is the standard 3D-LUT method; chaining a look LUT before a
// display/render LUT is the usual LMT -> output transform split (ACES).

#include <cstdint>

#include "tonemap/look/ColorBalanceRgb.h"
#include "tonemap/look/ColorEqualizer.h"
#include "tonemap/look/GamutLimit.h"
#include "tonemap/look/GradingCurves.h"
#include "tonemap/lut/LutChain.h"

namespace tonemap::look {

inline constexpr uint32_t kLookEngineTableSize = 65;

struct LookParams {
    colorbalance::Params colorBalance{};
    curves::Params curves{};
    colorequal::Params colorEqualizer{};
    // Where the colour equalizer runs. false: baked into the look table (65^3 is visibly off on smooth, saturated
    // colours such as skies, but the render is as cheap as colour balance): the viewfinder and video. true: per pixel
    // in the stage (LookPixelStage.h), exact: stills, where the cost is paid once per shot.
    bool equalizerPerPixel = false;
    gamutlimit::Params limit{};  // runs before the grading tools (A) and after them (B)
};

// True when no tool changes colour (the scene colour limit is on by default, so a default look is not neutral).
bool isNeutral(const LookParams& look);

// The look table, DWG / DI in and out, on a size^3 grid. Also the HDR gain map's look tap (LookPixelStage.h
// packLookTap). A neutral look gives the identity lattice. threads <= 1 runs inline; otherwise the B planes are
// split across that many threads.
lut::Lut3D bakeLook(const LookParams& look, uint32_t size, uint32_t threads = 1);

// The look engine's render chain (DWG / DI in): the look table, then `baseChain`'s stages (RAWR NTRL, or a
// Technical LUT in any declared input; the look table writes that input), then `lookLut` (LookTonemap.h
// bakeLookLut) when given. A `baseChain` without stages gives the look table alone (DWG / DI out), for tonemaps
// that run in the shader on scene-linear values after it (AgX, LookTonemap.h). The chain's output space and
// after-action are the base's. Fixed stage sizes for a given base, so TonemapEngine::updateUserLut() swaps looks
// without rebuilding the engine.
lut::LutChain bakeLookChain(const LookParams& look, const lut::LutChain& baseChain,
                            uint32_t size = kLookEngineTableSize, uint32_t threads = 1,
                            const lut::Lut3D* lookLut = nullptr);

}  // namespace tonemap::look
