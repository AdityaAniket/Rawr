// "Profile curve" tonemap (DNG SDK render), CPU reference. Sources: tonemap/tonemappers/ProfileCurve.h.
#include "tonemap/tonemappers/ProfileCurve.h"

#include <cmath>

namespace tonemap::tonemappers::profilecurve {
namespace {

using M3 = std::array<std::array<double, 3>, 3>;
using V3 = std::array<double, 3>;

inline double Pin(double lo, double x, double hi) { return std::fmax(lo, std::fmin(x, hi)); }
inline float PinF(float lo, float x, float hi) {  // Pin_real32
    const float t = x < hi ? x : hi;
    return lo > t ? lo : t;
}

// dng_matrix operator* (sum from 0.0 in m order)
M3 mul(const M3& A, const M3& B) {
    M3 C{};
    for (int j = 0; j < 3; j++)
        for (int k = 0; k < 3; k++) {
            C[j][k] = 0.0;
            for (int m = 0; m < 3; m++) C[j][k] += A[j][m] * B[m][k];
        }
    return C;
}
V3 mul(const M3& A, const V3& B) {
    V3 C{};
    for (int j = 0; j < 3; j++) {
        C[j] = 0.0;
        for (int m = 0; m < 3; m++) C[j] += A[j][m] * B[m];
    }
    return C;
}
// Invert3by3
M3 invert(const M3& A) {
    const double a00 = A[0][0], a01 = A[0][1], a02 = A[0][2];
    const double a10 = A[1][0], a11 = A[1][1], a12 = A[1][2];
    const double a20 = A[2][0], a21 = A[2][1], a22 = A[2][2];
    double t[3][3];
    t[0][0] = a11 * a22 - a21 * a12;
    t[0][1] = a21 * a02 - a01 * a22;
    t[0][2] = a01 * a12 - a11 * a02;
    t[1][0] = a20 * a12 - a10 * a22;
    t[1][1] = a00 * a22 - a20 * a02;
    t[1][2] = a10 * a02 - a00 * a12;
    t[2][0] = a10 * a21 - a20 * a11;
    t[2][1] = a20 * a01 - a00 * a21;
    t[2][2] = a00 * a11 - a10 * a01;
    const double det = a00 * t[0][0] + a01 * t[1][0] + a02 * t[2][0];
    M3 B{};
    for (int j = 0; j < 3; j++)
        for (int k = 0; k < 3; k++) B[j][k] = t[j][k] / det;
    return B;
}
// dng_xy_coord.cpp XYtoXYZ
V3 XYtoXYZ(double x, double y) {
    x = Pin(0.000001, x, 0.999999);
    y = Pin(0.000001, y, 0.999999);
    if (x + y > 0.999999) {
        const double scale = 0.999999 / (x + y);
        x *= scale;
        y *= scale;
    }
    return {x / y, 1.0, (1.0 - x - y) / y};
}
constexpr double kD50x = 0.3457, kD50y = 0.3585, kD65x = 0.3127, kD65y = 0.3290;  // D50_xy_coord, D65_xy_coord

// dng_color_spec.cpp MapWhiteMatrix
M3 mapWhiteMatrix(double x1, double y1, double x2, double y2) {
    const M3 Mb{{{0.8951, 0.2664, -0.1614}, {-0.7502, 1.7135, 0.0367}, {0.0389, -0.0685, 1.0296}}};
    V3 w1 = mul(Mb, XYtoXYZ(x1, y1));
    V3 w2 = mul(Mb, XYtoXYZ(x2, y2));
    for (int k = 0; k < 3; k++) {
        w1[k] = std::fmax(w1[k], 0.0);
        w2[k] = std::fmax(w2[k], 0.0);
    }
    M3 A{};
    for (int k = 0; k < 3; k++) A[k][k] = Pin(0.1, w1[k] > 0.0 ? w2[k] / w1[k] : 10.0, 10.0);
    return mul(mul(invert(Mb), A), Mb);
}

// dng_color_space::SetMatrixToPCS: returns {toPCS, fromPCS}
struct Space {
    M3 toPCS, fromPCS;
};
Space setMatrixToPCS(const M3& M) {
    const V3 W1 = mul(M, V3{1.0, 1.0, 1.0});
    const V3 W2 = XYtoXYZ(kD50x, kD50y);  // PCStoXYZ
    const M3 S{{{W2[0] / W1[0], 0, 0}, {0, W2[1] / W1[1], 0}, {0, 0, W2[2] / W1[2]}}};
    Space s;
    s.toPCS = mul(S, M);
    s.fromPCS = invert(s.toPCS);
    return s;
}
// dng_space_ProPhoto
const Space& proPhoto() {
    static const Space s =
        setMatrixToPCS(M3{{{0.7977, 0.1352, 0.0313}, {0.2880, 0.7119, 0.0001}, {0.0000, 0.0000, 0.8249}}});
    return s;
}
// Rec.2020 built the SDK way (ours: the SDK 1.4 has no Rec.2020 space)
const Space& rec2020() {
    static const Space s = [] {
        const double prim[3][2] = {{0.708, 0.292}, {0.170, 0.797}, {0.131, 0.046}};
        M3 P{};
        for (int c = 0; c < 3; c++) {
            const V3 v = XYtoXYZ(prim[c][0], prim[c][1]);
            for (int r = 0; r < 3; r++) P[r][c] = v[r];
        }
        const V3 S = mul(invert(P), XYtoXYZ(kD65x, kD65y));
        const M3 D{{{S[0], 0, 0}, {0, S[1], 0}, {0, 0, S[2]}}};
        return setMatrixToPCS(mul(mapWhiteMatrix(kD65x, kD65y, kD50x, kD50y), mul(P, D)));
    }();
    return s;
}

const float kAcr3[] = {
#include "ProfileCurveAcr3.inc"
};
constexpr uint32_t kAcr3Size = sizeof(kAcr3) / sizeof(kAcr3[0]);

// dng_spline_solver (Solve + Evaluate)
struct Spline {
    std::vector<double> X, Y, S;
    void solve() {
        const int count = int(X.size());
        const int start = 0, end = count;
        double A = X[start + 1] - X[start];
        double B = (Y[start + 1] - Y[start]) / A;
        S.resize(count);
        S[start] = B;
        int j;
        for (j = start + 2; j < end; ++j) {
            const double C = X[j] - X[j - 1];
            const double D = (Y[j] - Y[j - 1]) / C;
            S[j - 1] = (B * C + D * A) / (A + C);
            A = C;
            B = D;
        }
        S[end - 1] = 2.0 * B - S[end - 2];
        S[start] = 2.0 * S[start] - S[start + 1];
        if ((end - start) > 2) {
            std::vector<double> E(count), F(count), G(count);
            F[start] = 0.5;
            E[end - 1] = 0.5;
            G[start] = 0.75 * (S[start] + S[start + 1]);
            G[end - 1] = 0.75 * (S[end - 2] + S[end - 1]);
            for (j = start + 1; j < end - 1; ++j) {
                A = (X[j + 1] - X[j - 1]) * 2.0;
                E[j] = (X[j + 1] - X[j]) / A;
                F[j] = (X[j] - X[j - 1]) / A;
                G[j] = 1.5 * S[j];
            }
            for (j = start + 1; j < end; ++j) {
                A = 1.0 - F[j - 1] * E[j];
                if (j != end - 1) F[j] /= A;
                G[j] = (G[j] - G[j - 1] * E[j]) / A;
            }
            for (j = end - 2; j >= start; --j) G[j] = G[j] - F[j] * G[j + 1];
            for (j = start; j < end; ++j) S[j] = G[j];
        }
    }
    double evaluate(double x) const {
        const int count = int(X.size());
        if (x <= X[0]) return Y[0];
        if (x >= X[count - 1]) return Y[count - 1];
        int lower = 1, upper = count - 1;
        while (upper > lower) {
            const int mid = (lower + upper) >> 1;
            if (x == X[mid]) return Y[mid];
            if (x > X[mid])
                lower = mid + 1;
            else
                upper = mid;
        }
        const int j = lower;
        // EvaluateSplineSegment
        const double x0 = X[j - 1], y0 = Y[j - 1], s0 = S[j - 1], x1 = X[j], y1 = Y[j], s1 = S[j];
        const double A = x1 - x0, B = (x - x0) / A, C = (x1 - x) / A;
        return ((y0 * (2.0 - C + B) + (s0 * A * B)) * (C * C)) + ((y1 * (2.0 - B + C) - (s1 * A * C)) * (B * B));
    }
};

// dng_tone_curve::IsValid
bool validCurve(const std::vector<float>& xy) {
    const size_t n = xy.size() / 2;
    if (xy.size() % 2 != 0 || n < 2) return false;
    for (size_t j = 0; j < n; j++) {
        const double h = xy[2 * j], v = xy[2 * j + 1];
        if (!(h >= 0.0 && h <= 1.0 && v >= 0.0 && v <= 1.0)) return false;
        if (j > 0 && !(h > double(xy[2 * j - 2]))) return false;
    }
    return true;
}

// dng_1d_table::Initialize (subSample = false) + the guard entry
template <typename F>
std::vector<float> table(F&& function) {
    std::vector<float> t(kTableSize + 2);
    for (uint32_t j = 0; j <= uint32_t(kTableSize); j++) {
        const double x = j * (1.0 / double(kTableSize));
        t[j] = float(function(x));
    }
    t[kTableSize + 1] = t[kTableSize];
    return t;
}

// dng_1d_table::Interpolate
inline float interpolate(const std::vector<float>& t, float x) {
    const float y = x * float(kTableSize);
    const int32_t index = int32_t(y);
    const float z = float(index);
    const float fract = y - z;
    return t[index] * (1.0f - fract) + t[index + 1] * fract;
}

}  // namespace

double acr3(double x) {
    const float y = float(x) * float(kAcr3Size - 1);
    int32_t index = int32_t(y);
    index = index < 0 ? 0 : (index > int32_t(kAcr3Size) - 2 ? int32_t(kAcr3Size) - 2 : index);  // Pin_int32
    const float fract = y - float(index);
    return kAcr3[index] * (1.0f - fract) + kAcr3[index + 1] * fract;
}

Compiled compile(const Params& p) {
    Compiled c;
    const double exposure = p.exposure;
    {  // dng_render_task::Start: exposure / shadows ramp (Stage3Gain = ShadowScale = 1)
        const double white = 1.0 / std::pow(2.0, std::fmax(0.0, exposure));
        double black = double(p.shadows) * 1.0 * 1.0 * 0.001;
        black = std::fmin(black, 0.99 * white);
        // dng_function_exposure_ramp (white, black, minBlack = black)
        const double slope = (white == black) ? 0.0f : 1.0 / (white - black);
        const double kMaxCurveX = 0.5, kMaxCurveY = 1.0 / 16.0;
        const double radius = std::fmin(kMaxCurveX * black, kMaxCurveY / slope);
        const double qscale = radius > 0.0 ? slope / (4.0 * radius) : 0.0;
        c.ramp = table([&](double x) {
            if (x <= black - radius) return 0.0;
            if (x >= black + radius) return std::fmin((x - black) * slope, 1.0);
            const double y = x - (black - radius);
            return qscale * y * y;
        });
    }
    {  // tone curve: dng_1d_concatenate (dng_function_exposure_tone, profile curve or ACR3)
        const bool nop = exposure >= 0.0;
        double slope = 0.0, a = 0.0, b = 0.0, cc = 0.0;
        if (!nop) {
            slope = std::pow(2.0, exposure);
            a = 16.0 / 9.0 * (1.0 - slope);
            b = slope - 0.5 * a;
            cc = 1.0 - a - b;
        }
        auto exposureTone = [&](double x) {
            if (!nop) x = x <= 0.25 ? x * slope : (a * x + b) * x + cc;
            return x;
        };
        Spline spline;
        const bool profile = validCurve(p.toneCurve);
        if (profile) {
            for (size_t j = 0; j < p.toneCurve.size() / 2; j++) {
                spline.X.push_back(p.toneCurve[2 * j]);
                spline.Y.push_back(p.toneCurve[2 * j + 1]);
            }
            spline.solve();
        }
        c.tone = table([&](double x) {
            const double y = Pin(0.0, exposureTone(x), 1.0);
            return profile ? spline.evaluate(y) : acr3(y);
        });
    }
    // camera (Rec.2020) -> linear ProPhoto, scaled by the input scale (dng_matrix::Scale); ProPhoto -> final
    M3 toPro = mul(proPhoto().fromPCS, rec2020().toPCS);
    for (auto& row : toPro)
        for (double& v : row) v *= kInputScale;
    const M3 toFinal = mul(rec2020().fromPCS, proPhoto().toPCS);
    for (int r = 0; r < 3; r++)
        for (int k = 0; k < 3; k++) {
            c.toProPhoto[r][k] = float(toPro[r][k]);
            c.toFinal[r][k] = float(toFinal[r][k]);
        }
    return c;
}

color::Vec3 render(const Compiled& c, color::Vec3 in) {
    const auto& m = c.toProPhoto;
    // RefBaselineABCtoRGB (no camera clip)
    float r = m[0][0] * in[0] + m[0][1] * in[1] + m[0][2] * in[2];
    float g = m[1][0] * in[0] + m[1][1] * in[1] + m[1][2] * in[2];
    float b = m[2][0] * in[0] + m[2][1] * in[1] + m[2][2] * in[2];
    r = PinF(0.0f, r, 1.0f);
    g = PinF(0.0f, g, 1.0f);
    b = PinF(0.0f, b, 1.0f);
    // RefBaseline1DTable with the exposure ramp
    r = interpolate(c.ramp, r);
    g = interpolate(c.ramp, g);
    b = interpolate(c.ramp, b);
    // RefBaselineRGBTone
    float rr, gg, bb;
    auto tone = [&](float hi, float mid, float lo, float& oh, float& om, float& ol) {
        oh = interpolate(c.tone, hi);
        ol = interpolate(c.tone, lo);
        om = ol + ((oh - ol) * (mid - lo) / (hi - lo));
    };
    if (r >= g) {
        if (g > b)
            tone(r, g, b, rr, gg, bb);
        else if (b > r)
            tone(b, r, g, bb, rr, gg);
        else if (b > g)
            tone(r, b, g, rr, bb, gg);
        else {
            rr = interpolate(c.tone, r);
            gg = interpolate(c.tone, g);
            bb = gg;
        }
    } else {
        if (r >= b)
            tone(g, r, b, gg, rr, bb);
        else if (b > g)
            tone(b, g, r, bb, gg, rr);
        else
            tone(g, b, r, gg, bb, rr);
    }
    // RefBaselineRGBtoRGB
    const auto& o = c.toFinal;
    float R = o[0][0] * rr + o[0][1] * gg + o[0][2] * bb;
    float G = o[1][0] * rr + o[1][1] * gg + o[1][2] * bb;
    float B = o[2][0] * rr + o[2][1] * gg + o[2][2] * bb;
    return {PinF(0.0f, R, 1.0f), PinF(0.0f, G, 1.0f), PinF(0.0f, B, 1.0f)};
}

void packGpu(const Compiled& c, ProfileCurveGpu& g) {
    for (int i = 0; i < 16; i++) g.toProPhoto[i] = g.toFinal[i] = 0.f;
    for (int r = 0; r < 3; r++)
        for (int k = 0; k < 3; k++) {
            g.toProPhoto[k * 4 + r] = c.toProPhoto[r][k];
            g.toFinal[k * 4 + r] = c.toFinal[r][k];
        }
    for (int j = 0; j < kTableSize + 2; j++) {
        g.ramp[j] = c.ramp[j];
        g.tone[j] = c.tone[j];
    }
}

}  // namespace tonemap::tonemappers::profilecurve
