// darktable "color equalizer" per-pixel path: see include/tonemap/look/ColorEqualizer.h.
// Line-by-line port of darktable src/iop/colorequal.c (master 2dfd6bb7), same constants and operation order.
// The curve tables are float32 exactly like darktable: every float operation below is one IEEE float op (no
// contraction), transcendental results are computed in double and rounded to float.
#include "tonemap/look/ColorEqualizer.h"

#include <cmath>
#include <cstdint>

#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#endif

namespace tonemap::look::colorequal {
namespace {

constexpr float kPiF = 3.14159265358979323846f;   // M_PI_F
constexpr float k2PiF = 6.28318530717958647693f;  // DT_2PI_F
constexpr double kFltMin = 1.1754943508222875e-38;
constexpr double kNormMin = 1.52587890625e-5;  // src/common/math.h NORM_MIN = 2^-16
constexpr double kSatEffect = 2.0;
constexpr double kBrightEffect = 8.0;
constexpr float kAngleShift = 20.f;

// darktable's float working-profile matrices for linear Rec.2020 (lcms2 matrix-shaper profile as built by
// src/common/colorspaces.c, D50 colorants, read by _colorspaces_get_matrix_from_profile, inverted with mat3SSEinv),
// combined with CAT16 D50<->D65 (src/common/chromatic_adaptation.h) in float like colorequal.c process():
// kInM = XYZ_D50_to_D65_CAT16 * matrix_in (RGB -> XYZ D65), kOutM = matrix_out * XYZ_D65_to_D50_CAT16.
// Values are the float32 results of that derivation (darktable float arithmetic, lcms2 profile in double).
constexpr double kInM[3][3] = {
    {0.655125320f, 0.138216600f, 0.157010317f},
    {0.277262270f, 0.678897500f, 0.0438411050f},
    {0.00141842337f, 0.0491540544f, 1.03821886f},
};
constexpr double kOutM[3][3] = {
    {1.66293430f, -0.321330518f, -0.237917423f},
    {-0.681079388f, 1.60909951f, 0.0350521430f},
    {0.0299735144f, -0.0757431611f, 0.961853564f},
};

// ---------- darktable UCS 22 (src/common/colorspaces_inline_conversions.h) ----------
constexpr double kLStarRange = static_cast<double>(2.098883786377f);  // darktable defines both as float
constexpr double kLStarUpper = static_cast<double>(2.09885f);
constexpr double kHK = 1.33654221029386;
constexpr double kD65x = static_cast<double>(0.31271f);
constexpr double kD65y = static_cast<double>(0.32902f);

inline double yToLStar(double Y) {
    const double Yh = std::pow(Y, 0.631651345306265);
    return kLStarRange * Yh / (Yh + 1.12426773749357);
}
inline double lStarToY(double L) { return std::pow(1.12426773749357 * L / (kLStarRange - L), 1.5831518565279648); }

// xyY_to_dt_UCS_UV
inline void xyToUV(double x, double y, double& outU, double& outV) {
    double U = -0.783941002840055 * x + 0.277512987809202 * y + 0.153836578598858;
    double V = 0.745273540913283 * x - 0.205375866083878 * y - 0.165478376301988;
    const double D = 0.318707282433486 * x + 2.16743692732158 * y + 0.291320554395942;
    const double div = D >= 0 ? (D > kFltMin ? D : kFltMin) : (D < -kFltMin ? D : -kFltMin);
    U /= div;
    V /= div;
    const double Us = 1.39656225667 * U / (std::fabs(U) + 1.49217352929);
    const double Vs = 1.4513954287 * V / (std::fabs(V) + 1.52488637914);
    outU = -1.124983854323892 * Us - 0.980483721769325 * Vs;
    outV = 1.86323315098672 * Us + 1.971853092390862 * Vs;
}

// dt_UCS_JCH_to_xyY + dt_xyY_to_XYZ + output matrix. pL = L^0.6523997524738018 when known (else -1).
inline Vec3 jchToRgb(double J, double C, double H, double w, double pL) {
    const double Jw = J * w;
    const double L = Jw > kLStarUpper ? kLStarUpper : Jw < 0 ? 0 : Jw;  // CLAMPF
    if (L != Jw || pL < 0) pL = std::pow(L, 0.6523997524738018);
    const double Mc = L != 0 ? std::pow(C * w / (15.932993652962535 * pL), 0.8322850678616855) : 0;
    const double Up = Mc * std::cos(H), Vp = Mc * std::sin(H);
    const double Us = -5.037522385190711 * Up - 2.504856328185843 * Vp;
    const double Vs = 4.760029407436461 * Up + 2.874012963239247 * Vp;
    const double U = -1.49217352929 * Us / (std::fabs(Us) - 1.39656225667);
    const double V = -1.52488637914 * Vs / (std::fabs(Vs) - 1.4513954287);
    const double xD = 0.167171472114775 * U + 0.141299802443708 * V - 0.00801531300850582;
    const double yD = -0.150959086409163 * U - 0.155185060382272 * V - 0.00843312433578007;
    const double dD = 0.940254742367256 * U + 1.0 * V - 0.0256325967652889;
    const double div = dD >= 0 ? (dD > kFltMin ? dD : kFltMin) : (dD < -kFltMin ? dD : -kFltMin);
    const double x = xD / div, y = yD / div, Y = lStarToY(L);
    double X = 0, Yo = 0, Z = 0;
    if (y != 0) {
        X = Y * x / y;
        Yo = Y;
        Z = Y * (1 - x - y) / y;
    }
    const auto& M = kOutM;
    return {static_cast<float>(M[0][0] * X + M[0][1] * Yo + M[0][2] * Z),
            static_cast<float>(M[1][0] * X + M[1][1] * Yo + M[1][2] * Z),
            static_cast<float>(M[2][0] * X + M[2][1] * Yo + M[2][2] * Z)};
}

// ---------- gamut LUT (darktable_ucs_22_helpers.h dt_UCS_22_build_gamut_LUT), double ----------
inline double deltaH(double a, double b) {
    double d = a - b;
    d += d < -static_cast<double>(kPiF) ? static_cast<double>(k2PiF) : 0;
    d -= d > static_cast<double>(kPiF) ? static_cast<double>(k2PiF) : 0;
    return d;
}

std::array<double, kLutSize> buildGamutLut() {
    std::array<double, kLutSize> lut{};
    std::array<double, kLutSize> cnt{};
    const auto& M = kInM;
    double px[3], py[3];
    for (int c = 0; c < 3; ++c) {
        const double X = M[0][c] > 0 ? M[0][c] : 0, Y = M[1][c] > 0 ? M[1][c] : 0, Z = M[2][c] > 0 ? M[2][c] : 0;
        const double s = X + Y + Z;
        px[c] = X / s;
        py[c] = Y / s;
    }
    const double rx = px[0], ry = py[0], gx = px[1], gy = py[1], bx = px[2], by = py[2];
    const double wx = kD65x, wy = kD65y;
    const double hr = std::atan2(ry - wy, rx - wx), hg = std::atan2(gy - wy, gx - wx), hb = std::atan2(by - wy, bx - wx);
    const int N = 50 * kLutSize;
    for (int i = 0; i < N; ++i) {
        const double angle = -static_cast<double>(kPiF) + static_cast<double>(i) / N * static_cast<double>(k2PiF);
        const double ta = std::tan(angle);
        const double t1 = deltaH(angle, hb) / deltaH(hr, hb);
        const double t2 = deltaH(angle, hr) / deltaH(hg, hr);
        const double t3 = deltaH(angle, hg) / deltaH(hb, hg);
        double x = 0, y = 0;
        if (t1 >= 0 && t1 <= 1) {
            const double t = (wy - by + ta * (bx - wx)) / (ry - by + ta * (bx - rx));
            x = bx + t * (rx - bx);
            y = by + t * (ry - by);
        } else if (t2 >= 0 && t2 <= 1) {
            const double t = (wy - ry + ta * (rx - wx)) / (gy - ry + ta * (rx - gx));
            x = rx + t * (gx - rx);
            y = ry + t * (gy - ry);
        } else if (t3 >= 0 && t3 <= 1) {
            const double t = (wy - gy + ta * (gx - wx)) / (by - gy + ta * (gx - bx));
            x = gx + t * (bx - gx);
            y = gy + t * (by - gy);
        }
        double U, V;
        xyToUV(x, y, U, V);
        const double hue = std::atan2(V, U);
        // round half up (the argument is >= 0 here: hue >= -pi and M_PI_F > pi)
        int idx = static_cast<int>(
            std::floor((kLutSize - 1) * (hue + static_cast<double>(kPiF)) / static_cast<double>(k2PiF) + 0.5));
        if (idx < 0) idx += kLutSize;
        if (idx >= kLutSize) idx -= kLutSize;
        lut[idx] += U * U + V * V;
        cnt[idx] += 1;
    }
    for (int k = 0; k < kLutSize; ++k) lut[k] /= (cnt[k] > 1 ? cnt[k] : 1);
    return lut;
}

const std::array<double, kLutSize>& gamutLut() {
    static const std::array<double, kLutSize> lut = buildGamutLut();  // working gamut only: built once
    return lut;
}

// lookup_gamut: linear interpolation in a 512-entry LUT over [-pi, pi[, wrapping (also used for the curves)
template <class T>
inline double lookup(const std::array<T, kLutSize>& lut, double hue) {
    const double xt = kLutSize * (hue + static_cast<double>(kPiF)) / static_cast<double>(k2PiF);
    if (!std::isfinite(xt)) return lut[0];  // NaN / inf map to entry 0
    const double xp = std::floor(xt);
    const int xi = static_cast<int>(static_cast<int64_t>(xp) & (kLutSize - 1));
    const int xii = static_cast<int>(static_cast<int64_t>(std::ceil(xt)) & (kLutSize - 1));
    const double y0 = lut[xi];
    if (xi == xii) return y0;
    const double a = xt - xp;
    return a == 0 ? y0 : (lut[xii] - y0) * a + y0;  // mixf
}

// ---------- commit_params: periodic RBF interpolation, float32 like darktable ----------
inline float deg2radf(float d) {
    const float t = d * kPiF;
    return t / 180.f;
}
inline float hueNode(int k, float hs) {  // _get_hue_node
    float a = static_cast<float>(k * 360) / static_cast<float>(kNodes);
    a = a + hs;
    a = a + kAngleShift;
    return deg2radf(a);
}
inline float expF(float x) { return static_cast<float>(std::exp(static_cast<double>(x))); }
inline float cosF(float x) { return static_cast<float>(std::cos(static_cast<double>(x))); }

constexpr int kMaxCoef = 32;  // m = ceil(3 sqrt(c)) <= 24 for c <= pi / 0.05

struct Kernel {
    std::array<float, kMaxCoef> coef{};
    int m = 0;
    float operator()(float d) const {
        float s = 0.f;
        for (int l = 0; l < m; ++l) {
            const float ld = static_cast<float>(l) * d;
            const float t = coef[l] * cosF(ld);
            s = s + t;
        }
        return s;
    }
};

// src/iop/choleski.h pseudo_solve (normal equations, Cholesky-Banachiewicz in double). y is modified only if the
// decomposition succeeds (as darktable: otherwise the raw node values are used as weights).
bool pseudoSolve(const std::array<float, kNodes * kNodes>& A, std::array<float, kNodes>& y) {
    constexpr int n = kNodes;
    double As[n * n] = {}, ys[n] = {}, L[n * n] = {}, x[n] = {};
    for (int i = 0; i < n; ++i)
        for (int j = 0; j <= i; ++j) {
            double s = 0;
            for (int k = 0; k < n; ++k) s += static_cast<double>(A[k * n + i]) * A[k * n + j];
            As[i * n + j] = s;
        }
    for (int i = 0; i < n; ++i) {
        double s = 0;
        for (int k = 0; k < n; ++k) s += static_cast<double>(A[k * n + i]) * y[k];
        ys[i] = s;
    }
    if (!(As[0] > 0)) return false;
    bool valid = true;
    for (int i = 0; i < n; ++i)
        for (int j = 0; j <= i; ++j) {
            double s = 0;
            for (int k = 0; k < j; ++k) s += L[i * n + k] * L[j * n + k];
            if (i == j) {
                const double t = As[i * n + i] - s;
                if (t < 0) {
                    valid = false;
                    L[i * n + j] = NAN;
                } else {
                    L[i * n + j] = std::sqrt(t);
                }
            } else {
                const double t = L[j * n + j];
                if (t == 0) {
                    valid = false;
                    L[i * n + j] = NAN;
                } else {
                    L[i * n + j] = (As[i * n + j] - s) / t;
                }
            }
        }
    if (!valid) return false;
    for (int i = 0; i < n; ++i) {
        double s = ys[i];
        for (int j = 0; j < i; ++j) s -= L[i * n + j] * x[j];
        const double t = L[i * n + i];
        if (t == 0) return false;
        x[i] = s / t;
    }
    for (int i = n - 1; i >= 0; --i) {
        double s = x[i];
        for (int j = n - 1; j > i; --j) s -= L[j * n + i] * ys[j];
        const double t = L[i * n + i];
        if (t == 0) return false;
        ys[i] = s / t;
    }
    for (int i = 0; i < n; ++i) y[i] = static_cast<float>(ys[i]);
    return true;
}

// _periodic_RBF_interpolate -> 512 floats over [-pi, pi[
void rbfLut(std::array<float, kNodes> y, float smoothing, float hueShift, bool clip, std::array<float, kLutSize>& lut) {
    const float c = smoothing;
    Kernel kern;
    const float sq = std::sqrt(c);
    const float m3 = 3.f * sq;
    kern.m = static_cast<int>(std::ceil(m3));
    if (kern.m > kMaxCoef) kern.m = kMaxCoef;  // unreachable for smoothingHue >= 0.05
    for (int l = 0; l < kern.m; ++l) {         // exp(-l^2 / c)
        const float t = static_cast<float>(-l * l) / c;
        kern.coef[l] = expF(t);
    }
    std::array<float, kNodes> nodes{};
    for (int k = 0; k < kNodes; ++k) nodes[k] = hueNode(k, hueShift);
    std::array<float, kNodes * kNodes> A{};
    for (int i = 0; i < kNodes; ++i)
        for (int j = 0; j < kNodes; ++j) {
            const float d = nodes[i] - nodes[j];
            A[i * kNodes + j] = expF(kern(std::fabs(d)));
        }
    pseudoSolve(A, y);
    for (int i = 0; i < kLutSize; ++i) {
        const float deg = static_cast<float>(i * 360) / static_cast<float>(kLutSize);
        const float hue = deg2radf(deg) - kPiF;
        float v = 0.f;
        for (int k = 0; k < kNodes; ++k) {
            const float d = hue - nodes[k];
            const float t = y[k] * expF(kern(std::fabs(d)));
            v = v + t;
        }
        lut[i] = clip && v < 0 ? 0.f : v;  // clamp at 0
    }
}

}  // namespace

const std::array<std::array<double, 3>, 3>& rgbToXyzD65() {
    static const std::array<std::array<double, 3>, 3> m{{{kInM[0][0], kInM[0][1], kInM[0][2]},
                                                        {kInM[1][0], kInM[1][1], kInM[1][2]},
                                                        {kInM[2][0], kInM[2][1], kInM[2][2]}}};
    return m;
}
const std::array<std::array<double, 3>, 3>& xyzD65ToRgb() {
    static const std::array<std::array<double, 3>, 3> m{{{kOutM[0][0], kOutM[0][1], kOutM[0][2]},
                                                        {kOutM[1][0], kOutM[1][1], kOutM[1][2]},
                                                        {kOutM[2][0], kOutM[2][1], kOutM[2][2]}}};
    return m;
}

bool isNeutral(const Params& p) {
    for (int k = 0; k < kNodes; ++k)
        if (p.hue[k] != 0.f || p.sat[k] != 1.f || p.bright[k] != 1.f) return false;
    return true;
}

Prepared prepare(const Params& p) {
    Prepared out;
    const float hs = p.hueShift;
    rbfLut(p.sat, kPiF, hs, true, out.lutSat);
    std::array<float, kNodes> hueRad{};
    for (int k = 0; k < kNodes; ++k) hueRad[k] = deg2radf(p.hue[k]);
    const float invSmooth = 1.f / p.smoothingHue;
    rbfLut(hueRad, invSmooth * kPiF, hs, false, out.lutHue);
    rbfLut(p.bright, kPiF, hs, true, out.lutBright);
    // _prepare_process: Y_to_dt_UCS_L_star(exp2f(white_level))
    out.white = yToLStar(static_cast<float>(std::pow(2.0, static_cast<double>(p.whiteLevel))));
    out.gamut = gamutLut();
    return out;
}

Vec3 apply(Vec3 rgb, const Prepared& P) {
    const double r = rgb[0], g = rgb[1], b = rgb[2], w = P.white;
    const auto& M = kInM;
    // step 1: RGB -> XYZ D65 -> xyY -> dt UCS U*'V*', L*
    double X = M[0][0] * r + M[0][1] * g + M[0][2] * b;
    double Y = M[1][0] * r + M[1][1] * g + M[1][2] * b;
    double Z = M[2][0] * r + M[2][1] * g + M[2][2] * b;
    X = X < 0 ? 0 : X;  // clamp at 0 (NaN kept)
    Y = Y < 0 ? 0 : Y;
    Z = Z < 0 ? 0 : Z;
    const double sum = X + Y + Z;
    double u, v;
    xyToUV(sum > 0 ? X / sum : kD65x, sum > 0 ? Y / sum : kD65y, u, v);
    const double Ls = yToLStar(Y);
    // step 3: LUV -> JCH -> HSB, curve lookups
    const double J0 = Ls / w;
    const double C0 =
        15.932993652962535 * std::pow(Ls, 0.6523997524738018) * std::pow(u * u + v * v, 0.6007557017508491) / w;
    double H = std::atan2(v, u);
    double B = J0 * (std::pow(C0, kHK) + 1);
    double S = B > 0 ? C0 / B : 0;
    if (C0 > kNormMin) {
        const double ch = lookup(P.lutHue, H), cs = lookup(P.lutSat, H);
        const double bc = S * (lookup(P.lutBright, H) - 1);
        // step 5
        H += ch;
        S = S * (1 + kSatEffect * (cs - 1));
        B = B * (1 + kBrightEffect * bc);
    }
    S = S < 0 ? 0 : S;  // clamp at 0
    B = B < 0 ? 0 : B;
    // gamut_map_HSB, inlined so the JCH of an unclipped pixel and (J w)^0.652 are reused for the way back
    double C = S * B;
    double J = B / (std::pow(C, kHK) + 1);
    const double pJw = std::pow(J * w, 0.6523997524738018);
    const double maxC = 15.932993652962535 * pJw * std::pow(lookup(P.gamut, H), 0.6007557017508491) / w;
    const double Bb = J * (std::pow(maxC, kHK) + 1);
    const double Sb = Bb > 0 ? maxC / Bb : 0;
    const double soft = 0.8 * Sb;
    if (S > soft) {  // soft_clip
        const double nrm = Sb - soft;
        S = soft + (1 - std::exp(-(S - soft) / nrm)) * nrm;
        C = S * B;
        J = B / (std::pow(C, kHK) + 1);
        return jchToRgb(J, C, H, w, -1);
    }
    return jchToRgb(J, C, H, w, pJw);
}

}  // namespace tonemap::look::colorequal
