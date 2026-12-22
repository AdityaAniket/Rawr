#pragma once
// darktable "base curve" as the Custom curve tonemap: a drawn tone curve (monotone Hermite through up to 20 nodes)
// is the whole render. CPU reference of the per-pixel render; basecurve.glsl evaluates the same maths on the GPU.
//
// Reference: darktable commit 2dfd6bb7ca5f36bd78755192a71b6a07188ac552:
//   src/iop/basecurve.c (dt_iop_basecurve_params_t, basecurve_presets "neutral", _check_camera / reload_defaults
//     (the "neutral" preset matches any maker / model, so it is the default for cameras without their own),
//     commit_params (table + extrapolation fit), apply_legacy_curve, apply_curve, process_lut);
//   src/common/curve_tools.c (CurveDataSample, monotone_hermite_set, catmull_rom_val); src/gui/draw.h
//     (dt_draw_curve_new / add_point / calc_values); src/common/rgb_norms.h (dt_rgb_norm);
//   src/develop/imageop_math.h (dt_iop_estimate_exp, dt_iop_eval_exp).
// Verified against darktable's own code compiled unchanged.
//
// Values are linear on both axes (darktable's base curve is display-referred: x = 1 is the input that reaches
// the curve's last node). Below 1 the spline is evaluated directly; darktable reads it from a 65536-entry table
// of 16-bit samples (nearest lookup) instead, a speed shortcut whose quantisation (1/65536) is the only difference
// (darktableTable() rebuilds that table for verification). At and above 1 a power law fitted on the top 30% of
// darktable's table continues the curve (dt_iop_estimate_exp, same samples, so the same coefficients). Colour: "preserve colors" (default luminance: ratio = curve(norm) / norm on R, G, B), or none (each
// channel through the curve). Scene-linear Rec.2020 in, display-linear Rec.2020 out; the screen fit follows.
// Only the monotone Hermite spline type is ported (darktable's default; the cubic-spline / Catmull-Rom types
// and exposure fusion, a spatial filter off by default, are not).
#include <array>
#include <cstdint>
#include <vector>

#include "tonemap/color/ColorSpace.h"

namespace tonemap::tonemappers::basecurve {

inline constexpr int kMaxNodes = 20;  // MAXNODES

// dt_iop_rgb_norms_t
enum class Preserve : uint32_t { None = 0, Luminance = 1, Max = 2, Average = 3, Sum = 4, Norm = 5, Power = 6 };

struct Node {
    float x = 0.f, y = 0.f;  // 0..1 each
};

struct Params {
    std::array<Node, kMaxNodes> nodes{};
    int count = 0;  // basecurve_nodes
    Preserve preserve = Preserve::Luminance;
};

// darktable's "neutral" preset (its default for any camera without a measured curve).
Params neutral();

// Nodes need x strictly increasing, 2..20 of them, in 0..1 (darktable returns an error and leaves its table
// unchanged otherwise; the app keeps the last valid curve).
bool valid(const Params& p) noexcept;

struct Compiled {
    float unbounded[3];         // d->unbounded_coeffs
    Preserve preserve;
    float lumaRow[3];           // work profile matrix_in row 1 (XYZ D50 Y), the luminance norm
    // the spline itself (GPU)
    int count;
    float x[kMaxNodes], y[kMaxNodes], tangent[kMaxNodes + 1];
};
Compiled compile(const Params& p);

// One pixel: scene-linear Rec.2020 -> display-linear Rec.2020 (process_lut).
color::Vec3 render(const Compiled& c, color::Vec3 rec2020);

// The curve for one value (spline below 1, power law above), also for curve plots.
float curve(const Compiled& c, float x);

// darktable's d->table for this curve (0x10000 entries), for the parity check against darktable.
std::vector<float> darktableTable(const Compiled& c);

// std140 twin of basecurve.glsl RawrBaseCurve (384 bytes).
struct BaseCurveGpu {
    float header[4];               // node count, preserve (as float), first x, last x
    float ends[4];                 // first y, last y, unused, unused
    float unbounded[4];            // extrapolation coefficients, unused
    float luma[4];                 // luminance row, unused
    float nodes[kMaxNodes][4];     // x, y, tangent, unused
};
static_assert(sizeof(BaseCurveGpu) == 384, "std140 layout");
BaseCurveGpu packGpu(const Compiled& c);

}  // namespace tonemap::tonemappers::basecurve
