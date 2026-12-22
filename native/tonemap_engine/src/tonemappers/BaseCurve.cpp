// darktable base curve as the Custom curve tonemap, CPU reference. Sources: tonemap/tonemappers/BaseCurve.h.
#include "tonemap/tonemappers/BaseCurve.h"

#include <cfloat>
#include <cmath>

#include "tonemap/look/ColorBalanceRgb.h"  // darktable's work profile matrix_in

namespace tonemap::tonemappers::basecurve {
namespace {

constexpr float EPSILON = 2 * FLT_MIN;  // curve_tools.c
constexpr uint32_t kRes = 0x10000;

inline int CLAMP(int x, int lo, int hi) { return x > hi ? hi : (x < lo ? lo : x); }

// monotone_hermite_set (n >= 2, x strictly increasing); m has n + 1 entries
void monotoneHermiteSet(int n, const float* x, const float* y, float* m) {
    float delta[kMaxNodes] = {};
    for (int i = 0; i <= n; i++) m[i] = 0.f;
    for (int i = 0; i < n - 1; i++) delta[i] = (y[i + 1] - y[i]) / (x[i + 1] - x[i]);
    delta[n - 1] = delta[n - 2];
    m[0] = delta[0];
    m[n - 1] = delta[n - 1];
    for (int i = 1; i < n - 1; i++) m[i] = (delta[i - 1] + delta[i]) * .5f;
    for (int i = 0; i < n; i++) {
        if (std::fabs(delta[i]) < EPSILON) {
            m[i] = 0.0f;
            m[i + 1] = 0.0f;
        } else {
            const float alpha = m[i] / delta[i];
            const float beta = m[i + 1] / delta[i];
            const float tau = alpha * alpha + beta * beta;
            if (tau > 9.0f) {
                m[i] = 3.0f * alpha * delta[i] / std::sqrt(tau);
                m[i + 1] = 3.0f * beta * delta[i] / std::sqrt(tau);
            }
        }
    }
}

// catmull_rom_val (the Hermite basis darktable evaluates MONOTONE_HERMITE with; basis weights in double as there)
float hermiteVal(int n, const float* x, float xval, const float* y, const float* tangents) {
    int ival = n - 2;
    for (int i = 0; i < n - 2; i++)
        if (xval < x[i + 1]) {
            ival = i;
            break;
        }
    const float m0 = tangents[ival];
    const float m1 = tangents[ival + 1];
    const float h = x[ival + 1] - x[ival];
    const float dx = (xval - x[ival]) / h;
    const float dx2 = dx * dx;
    const float dx3 = dx * dx2;
    const float h00 = float((2.0 * dx3) - (3.0 * dx2) + 1.0);
    const float h10 = float((1.0 * dx3) - (2.0 * dx2) + dx);
    const float h01 = float((-2.0 * dx3) + (3.0 * dx2));
    const float h11 = float((1.0 * dx3) - (1.0 * dx2));
    return (h00 * y[ival]) + (h10 * h * m0) + (h01 * y[ival + 1]) + (h11 * h * m1);
}

// dt_iop_estimate_exp
void estimateExp(const float* x, const float* y, int num, float* coeff) {
    const float x0 = x[num - 1], y0 = y[num - 1];
    float g = 0.0f;
    int cnt = 0;
    for (int k = 0; k < num - 1; k++) {
        const float yy = y[k] / y0, xx = x[k] / x0;
        if (yy > 0.0f && xx > 0.0f) {
            const float gg = std::log(y[k] / y0) / std::log(x[k] / x0);
            g += gg;
            cnt++;
        }
    }
    if (cnt)
        g *= 1.0f / cnt;
    else
        g = 1.0f;
    coeff[0] = 1.0f / x0;
    coeff[1] = y0;
    coeff[2] = g;
}

inline float evalExp(const float* coeff, float x) { return coeff[1] * std::pow(x * coeff[0], coeff[2]); }

// Entry i of darktable's table: CurveDataSample (m_samplingRes = m_outputRes = 0x10000, box 0..1) then
// dt_draw_curve_smaple_values (min 0, max 1).
float tableSample(const Compiled& c, int i) {
    const int n = c.count;
    const float res = float(1.0 / float(kRes - 1));
    const int firstPointX = int(c.x[0] * float(kRes - 1));
    const int firstPointY = int(c.y[0] * float(kRes - 1));
    const int lastPointX = int(c.x[n - 1] * float(kRes - 1));
    const int lastPointY = int(c.y[n - 1] * float(kRes - 1));
    const int maxY = int(1.0f * float(kRes - 1)), minY = 0;
    int s;
    if (i < firstPointX)
        s = firstPointY;
    else if (i > lastPointX)
        s = lastPointY;
    else {
        int val = int(hermiteVal(n, c.x, float(i) * res, c.y, c.tangent) * float(kRes - 1) + 0.5);
        if (val > maxY) val = maxY;
        if (val < minY) val = minY;
        s = uint16_t(val);
    }
    return 0.0f + (1.0f - 0.0f) * float(uint16_t(s)) * (1.0f / 0x10000);
}

// The spline itself below 1: flat before the first and after the last node (CurveDataSample's end cases),
// catmull_rom_val between.
float spline(const Compiled& c, float v) {
    if (v < c.x[0]) return c.y[0];
    if (v > c.x[c.count - 1]) return c.y[c.count - 1];
    return hermiteVal(c.count, c.x, v, c.y, c.tangent);
}

// dt_rgb_norm
float norm(const Compiled& c, const color::Vec3& in) {
    switch (c.preserve) {
        case Preserve::Luminance:
            return c.lumaRow[0] * in[0] + c.lumaRow[1] * in[1] + c.lumaRow[2] * in[2];
        case Preserve::Max:
            return std::fmax(std::fmax(in[0], in[1]), in[2]);
        case Preserve::Sum:
            return in[0] + in[1] + in[2];
        case Preserve::Norm:
            return std::sqrt(in[0] * in[0] + in[1] * in[1] + in[2] * in[2]);
        case Preserve::Power: {
            const float R = in[0] * in[0], G = in[1] * in[1], B = in[2] * in[2];
            const float sum = R + G + B;
            return sum != 0.0f ? (in[0] * R + in[1] * G + in[2] * B) / sum : 0.0f;
        }
        default:
            return (in[0] + in[1] + in[2]) * 0x1.555556p-2f;  // mean3f (Average)
    }
}

}  // namespace

Params neutral() {
    Params p;
    const Node n[6] = {{0.0f, 0.0f}, {0.005f, 0.0025f}, {0.15f, 0.3f}, {0.4f, 0.7f}, {0.75f, 0.95f}, {1.0f, 1.0f}};
    for (int i = 0; i < 6; i++) p.nodes[i] = n[i];
    p.count = 6;
    p.preserve = Preserve::Luminance;
    return p;
}

bool valid(const Params& p) noexcept {
    if (p.count < 2 || p.count > kMaxNodes || uint32_t(p.preserve) > 6) return false;
    for (int i = 0; i < p.count; i++) {
        const Node& n = p.nodes[i];
        if (!(n.x >= 0.f && n.x <= 1.f && n.y >= 0.f && n.y <= 1.f)) return false;
        if (i > 0 && !(n.x > p.nodes[i - 1].x)) return false;
    }
    return true;
}

Compiled compile(const Params& p) {
    Compiled c{};
    c.preserve = p.preserve;
    const look::Mat3d& in = look::workingRgbToXyzD50();
    for (int k = 0; k < 3; k++) c.lumaRow[k] = float(in[1][k]);
    c.count = p.count;
    for (int i = 0; i < p.count; i++) {
        c.x[i] = p.nodes[i].x;  // anchors * box (0..1) + min (0): unchanged
        c.y[i] = p.nodes[i].y;
    }
    monotoneHermiteSet(c.count, c.x, c.y, c.tangent);

    // extrapolation fit on the top of the curve
    // (darktable reads it from its table: the same samples, computed for these four entries only)
    const float xm = p.nodes[c.count - 1].x;
    const float xs[4] = {0.7f * xm, 0.8f * xm, 0.9f * xm, 1.0f * xm};
    float ys[4];
    for (int k = 0; k < 4; k++) ys[k] = tableSample(c, CLAMP(int(xs[k] * float(kRes)), 0, 0xffff));
    estimateExp(xs, ys, 4, c.unbounded);
    return c;
}

std::vector<float> darktableTable(const Compiled& c) {
    std::vector<float> t(kRes);
    for (int i = 0; i < int(kRes); i++) t[i] = tableSample(c, i);
    return t;
}

float curve(const Compiled& c, float f) { return f < 1.0f ? spline(c, f) : evalExp(c.unbounded, f); }

color::Vec3 render(const Compiled& c, color::Vec3 in) {
    color::Vec3 out{};
    if (c.preserve == Preserve::None) {  // apply_legacy_curve
        for (int k = 0; k < 3; k++) {
            const float f = in[k] * 1.0f;
            out[k] = std::fmax(curve(c, f), 0.f);
        }
        return out;
    }
    // apply_curve
    float ratio = 1.f;
    const float lum = 1.0f * norm(c, in);
    if (lum > 0.f) {
        const float curveLum = curve(c, lum);
        ratio = 1.0f * curveLum / lum;
    }
    for (int k = 0; k < 3; k++) out[k] = std::fmax(ratio * in[k], 0.f);
    return out;
}

BaseCurveGpu packGpu(const Compiled& c) {
    BaseCurveGpu g{};
    g.header[0] = float(c.count);
    g.header[1] = float(uint32_t(c.preserve));
    g.header[2] = c.x[0];
    g.header[3] = c.x[c.count - 1];
    g.ends[0] = c.y[0];
    g.ends[1] = c.y[c.count - 1];
    for (int k = 0; k < 3; k++) {
        g.unbounded[k] = c.unbounded[k];
        g.luma[k] = c.lumaRow[k];
    }
    for (int i = 0; i < c.count; i++) {
        g.nodes[i][0] = c.x[i];
        g.nodes[i][1] = c.y[i];
        g.nodes[i][2] = c.tangent[i];
    }
    return g;
}

}  // namespace tonemap::tonemappers::basecurve
