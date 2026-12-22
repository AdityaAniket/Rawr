#pragma once
// Look engine tonemaps that run per pixel in tonemap.comp after the look table: Sigmoid,
// filmic rgb, Custom curve (darktable base curve) and Profile curve (DNG SDK render). Each takes the look
// table's output as scene-linear Rec.2020 and ends with the screen fit (ScreenFit.h), filmic with its own
// identical gamut mapping. Phone timing (tests/tonemappers/bench_tonemappers.cpp): per pixel each costs about
// what one more baked table would, filmic a little more.
//
// Look LUT: a screen-in / screen-out .cube applied after the tonemap with a strength. It is resampled
// once to an sRGB-encoded in / out table with the strength folded in (mixing with the identity is linear, which a
// tetrahedral lattice reproduces exactly) and goes last in the look engine chain; the shader applies it on the
// final output (converting P3 / Rec.709 output to and from sRGB around it).
//
// GPU data (TonemapCreateInfo::tonemapper): one buffer per frame slot. Offset 0: two RawrScreenFit blocks
// (sRGB, Display P3; shaders/tonemappers/screen_fit.glsl), binding 9. Offset kTonemapperPayloadOffset: the
// tonemap's own block, binding 10: SigmoidGpu, FilmicGpu x2 (sRGB, Display P3), BaseCurveGpu or
// ProfileCurveGpu.
#include <cstddef>
#include <cstdint>
#include <vector>

#include "tonemap/color/ColorSpace.h"
#include "tonemap/lut/LutChain.h"
#include "tonemap/tonemappers/BaseCurve.h"
#include "tonemap/tonemappers/FilmicRgb.h"
#include "tonemap/tonemappers/ProfileCurve.h"
#include "tonemap/tonemappers/ScreenFit.h"
#include "tonemap/tonemappers/Sigmoid.h"

namespace tonemap::look {

// tonemap.comp TONEMAPPER (specialization constant 4).
enum class Tonemapper : uint32_t { None = 0, Sigmoid = 1, Filmic = 2, CustomCurve = 3, ProfileCurve = 4 };

struct TonemapperSettings {
    Tonemapper kind = Tonemapper::None;
    tonemappers::sigmoid::Params sigmoid{};
    tonemappers::filmic::Params filmic{};
    tonemappers::basecurve::Params curve = tonemappers::basecurve::neutral();
    tonemappers::profilecurve::Params profile{};
};
bool operator==(const TonemapperSettings& a, const TonemapperSettings& b);
inline bool operator!=(const TonemapperSettings& a, const TonemapperSettings& b) { return !(a == b); }
bool valid(const TonemapperSettings& s) noexcept;

inline constexpr size_t kTonemapperPayloadOffset = 512;  // >= any minStorageBufferOffsetAlignment (<= 256)
inline constexpr size_t kTonemapperGpuBytes =
    kTonemapperPayloadOffset + sizeof(tonemappers::profilecurve::ProfileCurveGpu);

// The buffer image (kTonemapperGpuBytes bytes) for `s`; zeros after the payload. kind None packs the screen fit
// only.
std::vector<std::byte> packTonemapper(const TonemapperSettings& s);

// CPU reference of the shader's per-pixel part: scene-linear Rec.2020 -> linear output RGB (sRGB or Display P3
// primaries) in [0, 1].
struct CompiledTonemapper {
    Tonemapper kind = Tonemapper::None;
    // HDR render only (compileTonemapperHdr): Custom curve / Profile curve highlight stretch (0 = off), see below.
    float stretchKnee = 0.0f;
    float stretchWhite = 1.0f;
    tonemappers::sigmoid::Compiled sigmoid{};
    tonemappers::filmic::Compiled filmic[2]{};
    tonemappers::basecurve::Compiled curve{};
    tonemappers::profilecurve::Compiled profile{};
    tonemappers::screenfit::Compiled fit[2]{};
};
CompiledTonemapper compileTonemapper(const TonemapperSettings& s);
color::Vec3 tonemapperOutput(const CompiledTonemapper& c, color::Vec3 rec2020, bool displayP3);

// HDR render for the Ultra HDR gain map: the same tonemap with its white raised to the display headroom
// (headroom = display white / SDR white, > 1), so the gain map (HDR / SDR) carries the highlight range the SDR
// render clips. Everything below the highlights is the SDR render.
//  - Sigmoid: darktable's own rule. sigmoid.c _pipe_data() recompiles the curve with the target white scaled by the
//    output headroom, capped at 16 (1600 %, the slider's maximum), when "follow output peak" is on.
//  - filmic rgb: darktable does not scale it for HDR output; the "target white luminance" (white_point_target,
//    filmicrgb.c, 0..1600 %) is scaled by the headroom the same way Sigmoid's is (ours).
//  - Custom curve, Profile curve (ours: they have no white setting). The SDR render is unchanged; the HDR render
//    scales the unclipped display colour by a luminance gain g(Y) = 1 + (headroom - 1) * smoothstep(knee, 1, Y),
//    Y = Rec.2020 luminance of the display-linear colour: identity at and below the knee (C1, the smoothstep has no
//    slope there), headroom at display white, colour ratios (hue) untouched; the screen fit then runs with display
//    white = headroom. Chosen over (1) raising the white only, which leaves the Profile curve (clamps at 1) and
//    flat-topped curves without any highlight range, and (2) extending the curve's last segment on the scene axis,
//    whose gain depends on the curve's slope at the knee and stays near 1 for flat tops.
inline constexpr float kHdrCurveKnee = 0.6f;
CompiledTonemapper compileTonemapperHdr(const TonemapperSettings& s, float headroom);
// packTonemapper's buffer image with the HDR compile: the screen fit white = headroom, its config.y = the
// curve knee (0 = no stretch), config.z = headroom.
std::vector<std::byte> packTonemapperHdr(const TonemapperSettings& s, float headroom);

// The Look LUT as the engine runs it: `user` (an imported chain, any declared input / output) resampled to a
// sRGB-encoded in / out table, its result mixed with the input by `strength` (0..1). The grid is the largest
// stage size, 17 to 65. Input values outside the chain's domain clamp to it.
lut::Lut3D bakeLookLut(const lut::LutChain& user, float strength);

}  // namespace tonemap::look
