// Grading curves + Custom curve: see include/tonemap/look/GradingCurves.h.
// Line-by-line port of darktable curve_tools.c monotone_hermite_set() / catmull_rom_val() (double precision).
#include "tonemap/look/GradingCurves.h"

#include <cmath>

namespace tonemap::look {
namespace {

constexpr double kEpsilon = 2 * 1.1754943508222875e-38;  // curve_tools.c: 2 * FLT_MIN
const double kL2G = std::log2(0.18);
constexpr double kLn2 = 0.69314718055994530942;

inline double toStop(double v) { return std::log2(v) - kL2G; }
inline double toLin(double s) { return std::exp((s + kL2G) * kLn2); }

// Stable insertion sort by x (equal x keep input order), fixed capacity.
CurvePoints sortedPoints(const CurvePoints& in) {
    CurvePoints s = in;
    if (s.n < 0) s.n = 0;
    if (s.n > kMaxCurvePoints) s.n = kMaxCurvePoints;
    for (int i = 1; i < s.n; ++i) {
        const CurvePoint key = s.p[i];
        int j = i - 1;
        while (j >= 0 && s.p[j].x > key.x) {
            s.p[j + 1] = s.p[j];
            --j;
        }
        s.p[j + 1] = key;
    }
    return s;
}

bool onDiagonal(const CurvePoints& pts) {  // identity: all points on the diagonal
    for (int i = 0; i < pts.n; ++i)
        if (!(std::fabs(pts.p[i].x - pts.p[i].y) < 1e-9)) return false;
    return true;
}

}  // namespace

bool buildHermite(const CurvePoints& points, HermiteCurve& out) {
    const CurvePoints s = sortedPoints(points);
    out = HermiteCurve{};
    const int n = s.n;
    out.n = n;
    for (int i = 0; i < n; ++i) {
        out.x[i] = s.p[i].x;
        out.y[i] = s.p[i].y;
    }
    if (n < 2) return false;
    for (int i = 0; i < n - 1; ++i)
        if (out.x[i + 1] <= out.x[i]) return false;
    // darktable monotone_hermite_set(), verbatim (m has n + 1 entries, the loop touches m[n])
    const auto& x = out.x;
    const auto& y = out.y;
    auto& m = out.m;
    std::array<double, kMaxCurvePoints> delta{};
    for (int i = 0; i < n - 1; ++i) delta[i] = (y[i + 1] - y[i]) / (x[i + 1] - x[i]);
    delta[n - 1] = delta[n - 2];
    m[0] = delta[0];
    m[n - 1] = delta[n - 1];
    for (int i = 1; i < n - 1; ++i) m[i] = (delta[i - 1] + delta[i]) * 0.5;
    for (int i = 0; i < n; ++i) {
        if (std::fabs(delta[i]) < kEpsilon) {
            m[i] = 0;
            m[i + 1] = 0;
        } else {
            const double alpha = m[i] / delta[i], beta = m[i + 1] / delta[i], tau = alpha * alpha + beta * beta;
            if (tau > 9) {
                m[i] = 3 * alpha * delta[i] / std::sqrt(tau);
                m[i + 1] = 3 * beta * delta[i] / std::sqrt(tau);
            }
        }
    }
    out.valid = true;
    return true;
}

double evalHermite(const HermiteCurve& c, double v) {
    const auto& x = c.x;
    const auto& y = c.y;
    const auto& m = c.m;
    const int n = c.n;
    if (v <= x[0]) return y[0] + m[0] * (v - x[0]);
    if (v >= x[n - 1]) return y[n - 1] + m[n - 1] * (v - x[n - 1]);
    int i = n - 2;
    for (int k = 0; k < n - 2; ++k)
        if (v < x[k + 1]) {
            i = k;
            break;
        }
    const double h = x[i + 1] - x[i], t = (v - x[i]) / h, t2 = t * t, t3 = t2 * t;
    return (2 * t3 - 3 * t2 + 1) * y[i] + (t3 - 2 * t2 + t) * h * m[i] + (-2 * t3 + 3 * t2) * y[i + 1] +
           (t3 - t2) * h * m[i + 1];
}

// ---------------------------------------------------------------- grading curves
namespace curves {

CurvePoints identityPoints() {
    CurvePoints c;
    c.p[0] = {-8.0, -8.0};
    c.p[1] = {6.0, 6.0};
    c.n = 2;
    return c;
}

bool isNeutral(const Params& p) {
    for (int k = 0; k < kChannels; ++k)
        if (!onDiagonal(p.ch[k])) return false;
    return true;
}

Prepared prepare(const Params& p) {
    Prepared out;
    for (int k = 0; k < kChannels; ++k) {
        const bool ok = buildHermite(p.ch[k], out.c[k]);
        out.identity[k] = !ok || onDiagonal(p.ch[k]);
    }
    return out;
}

// Luminance weights = Rec.2020 Y (darktable dt_rgb_norm luminance with the linear Rec.2020 working profile).
Vec3 apply(Vec3 rgb, const Prepared& P) {
    double r = rgb[0], g = rgb[1], b = rgb[2];
    if (!P.identity[L]) {
        const double Y = 0.2627 * r + 0.6780 * g + 0.0593 * b;
        if (Y > 0) {
            const double k = toLin(evalHermite(P.c[L], toStop(Y))) / Y;
            r *= k;
            g *= k;
            b *= k;
        }
    }
    if (!P.identity[R] && r > 0) r = toLin(evalHermite(P.c[R], toStop(r)));
    if (!P.identity[G] && g > 0) g = toLin(evalHermite(P.c[G], toStop(g)));
    if (!P.identity[B] && b > 0) b = toLin(evalHermite(P.c[B], toStop(b)));
    return {static_cast<float>(r), static_cast<float>(g), static_cast<float>(b)};
}

}  // namespace curves

}  // namespace tonemap::look
