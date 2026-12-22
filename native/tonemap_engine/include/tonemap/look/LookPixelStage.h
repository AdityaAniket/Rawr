#pragma once
// Look engine per-pixel stage data: scene colour limit (A) + colour equalizer, run on the GPU by
// shaders/look/look_stage.glsl right before the look table, for a look with LookParams::equalizerPerPixel (stills);
// and, for a table-free look, colour limit (A) and (B). A look whose equalizer is baked (LookBake.h) has no stage.
#include <array>
#include <cstdint>
#include <vector>

#include "tonemap/look/LookBake.h"

namespace tonemap::look {

// std430 image of the shader's RawrLookStageBuffer.
struct LookPixelStageGpu {
    std::array<uint32_t, 4> flags{};  // x: bit0 limit, bit1 limit clip negatives, bit2 equalizer, bit3 hue curve set
    // x: limit compression (1 / gamut), y: equalizer white L*, z: 1 / white L*, w: log2(15.933 / white L*)
    std::array<float, 4> params{};
    // Row-major 3x3, one vec4 per row: 0 DWG->Rec.2020, 1 Rec.2020->DWG, 2 limit RGB->XYZ D50,
    // 3 limit XYZ D50->RGB, 4 equalizer RGB->XYZ D65, 5 equalizer XYZ D65->RGB.
    std::array<std::array<float, 4>, 18> m{};
    // Equalizer tables, 512 entries over the UCS hue circle [-pi, pi[ (colorequal::kLutSize): per entry
    // (hue shift in rad, saturation gain, brightness gain, Rec.2020 gamut boundary M^2) and (cos, sin) of the shift.
    std::array<std::array<float, 4>, 512> curve{};
    std::array<std::array<float, 2>, 512> rot{};
};
static_assert(sizeof(LookPixelStageGpu) == 16 + 16 + 18 * 16 + 512 * 16 + 512 * 8, "std430 layout");

constexpr uint32_t kLookStageLimit = 1u, kLookStageLimitClip = 2u, kLookStageEqualizer = 4u, kLookStageHue = 8u;
// Table-free look (packEngineStage): the engine skips the look table, so the stage also runs colour limit (B) after
// the equalizer. kLookStageNoTable is the engine's pipeline switch (no table lookup, no DaVinci Intermediate round
// trip); kLookStageLimitAfter is colour limit (B), which the table otherwise holds. Not set for the HDR gain map's
// look tap (it always samples the table).
constexpr uint32_t kLookStageLimitAfter = 32u, kLookStageNoTable = 16u;
// The bits that make the stage itself run (a look engine binds its LOOK_STAGE pipeline variant on these).
constexpr uint32_t kLookStageRunMask = kLookStageLimit | kLookStageEqualizer;

// The stage runs in front of the table only for a per-pixel equalizer that is on; colour limit (A) then moves from
// the table into the stage (bakeLook leaves it out), keeping darktable's order. Otherwise flags = 0 and the stage is
// a bypass.
bool needsPixelStage(const LookParams& look);
LookPixelStageGpu packPixelStage(const LookParams& look);

// True when the look table adds nothing the per-pixel stage cannot do: no colour balance, no grading curves and no
// baked colour equalizer (colour limit and a per-pixel equalizer run in the stage, see packEngineStage), and the
// render after the table starts in DWG / DI (RAWR NTRL, a Technical LUT declared in DWG / DI, or none: the
// scene-linear tonemaps and AgX), whose first table clamps its own input. Then the table is the identity apart from
// what the stage does and the engine can leave it out.
bool tableSkippable(const LookParams& look, const lut::LutChain& baseChain);

// The stage for a look engine whose render chain is bakeLookChain(look, baseChain, ...). When tableSkippable() it
// is the table-free form (colour limit A, a per-pixel equalizer and colour limit B per pixel, kLookStageNoTable):
// the engine then needs neither the table lookup nor, for the scene-linear tonemaps and AgX, any DaVinci
// Intermediate conversion. Otherwise it is packPixelStage(look). The baked chain is the same either way.
LookPixelStageGpu packEngineStage(const LookParams& look, const lut::LutChain& baseChain);

// CPU reference of the stage (DWG / DI in and out, like the shader's rawrLookStageDi), for tests.
color::Vec3 pixelStageDi(const LookParams& look, color::Vec3 di);
// CPU reference of the table-free stage: linear DWG in, linear DWG out (colour limit A, equalizer, colour limit B),
// negative light clipped to 0 and light above DaVinci Intermediate's 1.0 clipped to its linear value.
color::Vec3 tablelessStageDwg(const LookParams& look, color::Vec3 dwg);

// Look tap for consumers outside tonemap.comp (the HDR gain map, shaders/look/look_tap.glsl): the std430 image
// of RawrLookTapBuffer, i.e. matrices between the consumer's linear space and DWG linear, the table size, then
// lookTable (the look engine chain's first stage, bakeLook) as vec4 texels. Pair it with packPixelStage.
std::vector<float> packLookTap(const lut::Lut3D& lookTable, const color::Mat3& linearToDwg,
                               const color::Mat3& dwgToLinear);
// CPU reference of the tap (rawrLookTap), for tests.
color::Vec3 lookTapLinear(const LookParams& look, const lut::Lut3D& lookTable, const color::Mat3& linearToDwg,
                          const color::Mat3& dwgToLinear, color::Vec3 linear);

}  // namespace tonemap::look
