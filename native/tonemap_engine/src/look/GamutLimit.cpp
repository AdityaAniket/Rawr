// Scene colour limit (darktable colour calibration gamut handling); see include/tonemap/look/GamutLimit.h.
// Same operation order and constants as darktable channelmixerrgb.c; fmax/fmin follow C fmaxf/fminf (a NaN
// operand is dropped), as darktable does. Checked against darktable's own code compiled verbatim.

#include "tonemap/look/GamutLimit.h"

#include <cmath>
#include <limits>

#if defined(__clang__)
#pragma clang fp contract(off)
#endif

namespace tonemap::look::gamutlimit {
namespace {

using std::fmax;
using std::fmin;

constexpr double NORM_MIN = 1.52587890625e-05;   // darktable common/math.h
constexpr double INVERSE_SQRT_3 = 0.5773502691896258;
constexpr double D50xy[2] = {0.34567, 0.35850};  // darktable common/colorspaces.h D50xyY
constexpr double D50uv[2] = {0.20915914598542354, 0.488075320769787};

inline Vec3d mv(const Mat3d& m, const Vec3d& c) {
    return {m[0][0] * c[0] + m[0][1] * c[1] + m[0][2] * c[2], m[1][0] * c[0] + m[1][1] * c[1] + m[1][2] * c[2],
            m[2][0] * c[0] + m[2][1] * c[1] + m[2][2] * c[2]};
}
// dt_vector_max_nan / dt_vector_clipneg_nan: fmaxf per channel (NaN -> the bound)
inline Vec3d vmax(const Vec3d& c, double lo) { return {fmax(c[0], lo), fmax(c[1], lo), fmax(c[2], lo)}; }
inline Vec3d clipneg(const Vec3d& c) { return vmax(c, 0); }
// darktable common/math.h euclidean_norm(): the norm never drops below NORM_MIN
inline double euclideanNorm(const Vec3d& c) { return fmax(std::sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]), NORM_MIN); }

// darktable channelmixerrgb.c _luma_chroma() at neutral saturation and lightness (version 3). Not an identity:
// a pixel whose norm is below NORM_MIN is rescaled to that norm.
Vec3d lumaChroma(const Vec3d& in) {
    double norm = euclideanNorm(in);
    const double avg = fmax((in[0] + in[1] + in[2]) / 3, NORM_MIN);
    if (!(norm > 0 && avg > 0)) return in;
    norm *= INVERSE_SQRT_3;
    Vec3d r{in[0] / norm, in[1] / norm, in[2] / norm};
    for (double& v : r) v = fmax(v, v < 0 ? v : 0);  // mix(r, 1, 0) floored at min_ratio
    norm /= euclideanNorm(r) * INVERSE_SQRT_3;
    // darktable then scales by max(1 + mix / avg, 0) = 1 at lightness 0
    return {r[0] * norm, r[1] * norm, r[2] * norm};
}

// darktable channelmixerrgb.c _gamut_mapping()
Vec3d gamutMapping(const Vec3d& XYZ, double compression, bool clip) {
    const double sum = XYZ[0] + XYZ[1] + XYZ[2], Y = XYZ[1];
    double x = sum > 0 ? XYZ[0] / sum : D50xy[0], y = sum > 0 ? XYZ[1] / sum : D50xy[1];
    double den = -2 * x + 12 * y + 3;
    double uv[2] = {4 * x / den, 9 * y / den};
    const double d[2] = {D50uv[0] - uv[0], D50uv[1] - uv[1]};
    const double Delta = Y * (d[0] * d[0] + d[1] * d[1]);
    const double corr = compression == 0 ? 0 : compression == 1 ? Delta : std::pow(Delta, compression);
    for (int c = 0; c < 2; c++) {
        const double t = corr * d[c] + uv[c];
        uv[c] = uv[c] > D50uv[c] ? fmax(t, D50uv[c]) : fmin(t, D50uv[c]);
    }
    den = 6 * uv[0] - 16 * uv[1] + 12;
    x = 9 * uv[0] / den;
    y = 4 * uv[1] / den;
    if (clip) {
        x = fmax(x, 0);
        y = fmax(y, 0);
    }
    y = fmax(y, NORM_MIN);
    const double s = x + y;
    if (s >= 1) {
        x /= s;
        y /= s;
    }
    if (y == 0) return {0, 0, 0};
    return {Y * x / y, Y, Y * (1 - x - y) / y};
}

}  // namespace

bool isNeutral(const Params& p) { return !p.on; }

Prepared prepare(const Params& p) {
    Prepared P{};
    P.c = p.gamut == 0 ? 0 : 1 / p.gamut;
    P.clip = p.clip;
    P.in = workingRgbToXyzD50();
    P.out = workingXyzD50ToRgb();
    return P;
}

Vec3d apply(const Vec3d& rgb, const Prepared& P) {
    // darktable: dt_vector_max_nan(in, clip ? 0 : -FLT_MAX)
    Vec3d t = vmax(rgb, P.clip ? 0.0 : -static_cast<double>(std::numeric_limits<float>::max()));
    t = mv(P.in, t);
    if (P.clip) t = clipneg(t);
    t = mv(P.out, gamutMapping(t, P.c, P.clip));
    if (P.clip) t = clipneg(t);
    t = lumaChroma(t);
    if (P.clip) t = clipneg(t);
    t = mv(P.in, t);
    if (P.clip) t = clipneg(t);
    t = mv(P.out, t);
    if (P.clip) t = clipneg(t);
    return t;
}

color::Vec3 apply(color::Vec3 rgb, const Prepared& prepared) {
    const Vec3d o = gamutlimit::apply(Vec3d{rgb[0], rgb[1], rgb[2]}, prepared);
    return {static_cast<float>(o[0]), static_cast<float>(o[1]), static_cast<float>(o[2])};
}

}  // namespace tonemap::look::gamutlimit
