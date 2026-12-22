#pragma once
// Grading curves L / R / G / B in stops, after darktable rgbcurve / curve_tools (below). The Custom curve tonemap
// is tonemap/tonemappers/BaseCurve.h.
//
// References:
// - Interpolation: darktable src/common/curve_tools.c (master 2dfd6bb7) monotone_hermite_set() for the tangents
//   (Fritsch & Carlson 1980 limiter, tau > 9) and catmull_rom_val() for evaluation (darktable's spline_val
//   evaluates MONOTONE_HERMITE with catmull_rom_val: the same cubic Hermite basis).
// - Grading modes: darktable src/iop/rgbcurve.c process(): "RGB, linked channels" with preserve colors =
//   luminance = the L curve (ratio = curve(Y) / Y applied to R, G, B); "RGB, independent channels" = the R / G / B
//   curves. L runs first, then R / G / B.
//
// Ours (flagged): x and y in stops from mid-grey 0.18; the curves continue outside the outer points
// with the end tangent (darktable fits a power law there, a straight line in log-log) and leave values <= 0
// unchanged.
//
// Points are sorted by x in prepare(). A curve with fewer than 2 points or two points with the same x is invalid
// (darktable monotone_hermite_set() rejects it): the channel then stays identity.
#include <array>
#include <cstdint>

#include "tonemap/color/ColorSpace.h"

namespace tonemap::look {

using Vec3 = color::Vec3;

constexpr int kMaxCurvePoints = 16;

struct CurvePoint {
    double x = 0.0;
    double y = 0.0;
};

// Fixed-capacity point list (no heap).
struct CurvePoints {
    std::array<CurvePoint, kMaxCurvePoints> p{};
    int n = 0;
};

// Prepared monotone Hermite curve (sorted points + darktable tangents; m has n + 1 entries like curve_tools.c).
struct HermiteCurve {
    std::array<double, kMaxCurvePoints> x{};
    std::array<double, kMaxCurvePoints> y{};
    std::array<double, kMaxCurvePoints + 1> m{};
    int n = 0;
    bool valid = false;
};

// darktable monotone_hermite_set() on sorted points; returns false (curve invalid) for n < 2 or non-increasing x.
bool buildHermite(const CurvePoints& points, HermiteCurve& out);
// darktable catmull_rom_val() inside the points; end-tangent lines outside. Requires a valid curve.
double evalHermite(const HermiteCurve& c, double v);

namespace curves {

constexpr double kSpanMin = -10.0, kSpanMax = 8.0;  // stops shown on the graph
constexpr double kMinDx = 0.1;                       // stops between points (UI rule)
enum Channel : int { L = 0, R, G, B, kChannels };

// Default per channel: identity [(-8, -8), (6, 6)] in stops.
CurvePoints identityPoints();

struct Params {
    std::array<CurvePoints, kChannels> ch{identityPoints(), identityPoints(), identityPoints(), identityPoints()};
};

struct Prepared {
    std::array<HermiteCurve, kChannels> c{};
    std::array<bool, kChannels> identity{true, true, true, true};  // skipped (all points on the diagonal)
};

bool isNeutral(const Params& p);
Prepared prepare(const Params& p);
// Scene-linear Rec.2020 D65 in and out. L = Rec.2020 luminance ratio, then R / G / B per channel.
Vec3 apply(Vec3 rgb, const Prepared& prepared);

}  // namespace curves

}  // namespace tonemap::look
