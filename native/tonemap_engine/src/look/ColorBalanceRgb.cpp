// darktable "color balance rgb" port; see include/tonemap/look/ColorBalanceRgb.h for scope and citations.
// Same constants and operation order as darktable; where they matter, the edge-case semantics of the
// reference values it is verified against (max/min propagate NaN, round ties toward +inf) and the float rounding of
// darktable's stored matrices and float constants.

#include "tonemap/look/ColorBalanceRgb.h"

#include <cmath>
#include <cstdint>
#include <limits>

// Keep a*b+c as two roundings (no FMA contraction) so results match the double reference bit for bit
// wherever a discontinuity (gamut LUT binning, branch thresholds) could amplify a 1-ulp difference.
#if defined(__clang__)
#pragma clang fp contract(off)
#endif

namespace tonemap::look {
namespace {

// max / min: NaN if either argument is NaN; +0 beats -0 in max, -0 beats +0 in min.
inline double jmax(double a, double b) {
    if (a != a || b != b) return std::numeric_limits<double>::quiet_NaN();
    if (a == b) return std::signbit(a) ? b : a;
    return a > b ? a : b;
}
inline double jmin(double a, double b) {
    if (a != a || b != b) return std::numeric_limits<double>::quiet_NaN();
    if (a == b) return std::signbit(a) ? a : b;
    return a < b ? a : b;
}
constexpr double f32(double v) { return static_cast<float>(v); }  // round to float32
// 32-bit integer conversion: NaN / inf -> 0, otherwise modulo 2^32
inline int32_t toInt32(double v) {
    if (!std::isfinite(v)) return 0;
    const double t = std::trunc(v);
    const double m = std::fmod(t, 4294967296.0);
    const int64_t u = static_cast<int64_t>(m < 0 ? m + 4294967296.0 : m);
    return static_cast<int32_t>(static_cast<uint32_t>(u));
}

constexpr double kPi = 3.14159265358979323846;
constexpr double FLT_MIN_D = 1.1754943508222875e-38;
constexpr double M_PI_F = f32(kPi);
constexpr double DT_2PI_F = f32(2 * kPi);
constexpr int LUT_ELEM = 512;  // darktable src/common/math.h

Mat3d mul33(const Mat3d& A, const Mat3d& B) {
    Mat3d C{};
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) C[i][j] = A[i][0] * B[0][j] + A[i][1] * B[1][j] + A[i][2] * B[2][j];
    return C;
}
Mat3d roundM(Mat3d M) {  // darktable stores matrices as float
    for (auto& r : M)
        for (auto& v : r) v = f32(v);
    return M;
}
// darktable src/common/matrices.c: mat3SSEinv (cofactor inverse)
Mat3d inv33(const Mat3d& a) {
    auto A = [&](int y, int x) { return a[y - 1][x - 1]; };
    const double det = A(1, 1) * (A(3, 3) * A(2, 2) - A(3, 2) * A(2, 3)) -
                       A(2, 1) * (A(3, 3) * A(1, 2) - A(3, 2) * A(1, 3)) +
                       A(3, 1) * (A(2, 3) * A(1, 2) - A(2, 2) * A(1, 3));
    const double d = 1 / det;
    Mat3d r{};
    r[0] = {d * (A(3, 3) * A(2, 2) - A(3, 2) * A(2, 3)), -d * (A(3, 3) * A(1, 2) - A(3, 2) * A(1, 3)),
            d * (A(2, 3) * A(1, 2) - A(2, 2) * A(1, 3))};
    r[1] = {-d * (A(3, 3) * A(2, 1) - A(3, 1) * A(2, 3)), d * (A(3, 3) * A(1, 1) - A(3, 1) * A(1, 3)),
            -d * (A(2, 3) * A(1, 1) - A(2, 1) * A(1, 3))};
    r[2] = {d * (A(3, 2) * A(2, 1) - A(3, 1) * A(2, 2)), -d * (A(3, 2) * A(1, 1) - A(3, 1) * A(1, 2)),
            d * (A(2, 2) * A(1, 1) - A(2, 1) * A(1, 2))};
    return r;
}

// ---------- working profile: darktable linear Rec2020 (lcms cmsCreateRGBProfile) ----------
// lcms: _cmsBuildRGB2XYZtransferMatrix + _cmsAdaptMatrixToD50 (Bradford, D50 = 0.9642, 1, 0.8249)
Mat3d lcmsRgbToXyzD50(const double white[2], const double prim[3][2]) {
    const double xn = white[0], yn = white[1];
    const double xr = prim[0][0], yr = prim[0][1], xg = prim[1][0], yg = prim[1][1], xb = prim[2][0],
                 yb = prim[2][1];
    const Mat3d P{{{xr, xg, xb}, {yr, yg, yb}, {1 - xr - yr, 1 - xg - yg, 1 - xb - yb}}};
    const Mat3d Pi = inv33(P);
    const double W[3] = {xn / yn, 1, (1 - xn - yn) / yn};
    double c[3];
    for (int i = 0; i < 3; i++) c[i] = Pi[i][0] * W[0] + Pi[i][1] * W[1] + Pi[i][2] * W[2];
    const Mat3d M{{{c[0] * xr, c[1] * xg, c[2] * xb},
                   {c[0] * yr, c[1] * yg, c[2] * yb},
                   {c[0] * (1 - xr - yr), c[1] * (1 - xg - yg), c[2] * (1 - xb - yb)}}};
    const Mat3d brad{{{0.8951, 0.2664, -0.1614}, {-0.7502, 1.7135, 0.0367}, {0.0389, -0.0685, 1.0296}}};
    const double* src = W;
    const double dst[3] = {0.9642, 1.0, 0.8249};
    double cs[3], cd[3];
    for (int i = 0; i < 3; i++) {
        cs[i] = brad[i][0] * src[0] + brad[i][1] * src[1] + brad[i][2] * src[2];
        cd[i] = brad[i][0] * dst[0] + brad[i][1] * dst[1] + brad[i][2] * dst[2];
    }
    const Mat3d D{{{cd[0] / cs[0], 0, 0}, {0, cd[1] / cs[1], 0}, {0, 0, cd[2] / cs[2]}}};
    const Mat3d chad = mul33(inv33(brad), mul33(D, brad));
    return mul33(chad, M);
}
const double D65xy[2] = {0.31271, 0.32902};  // darktable src/common/colorspaces.h D65xyY
const double REC2020_PRIM[3][2] = {{0.708, 0.292}, {0.17, 0.797}, {0.131, 0.046}};

// darktable src/common/chromatic_adaptation.h
const Mat3d XYZ_D50_to_D65_CAT16{{{9.89466254e-01, -4.00304626e-02, 4.40530317e-02},
                                  {-5.40518733e-03, 1.00666069e+00, -1.75551955e-03},
                                  {-4.03920992e-04, 1.50768030e-02, 1.30210211e+00}}};
const Mat3d XYZ_D65_to_D50_CAT16{{{1.01085433e+00, 4.07086103e-02, -3.41445825e-02},
                                  {5.42814201e-03, 9.93581926e-01, 1.15592039e-03},
                                  {2.50722468e-04, -1.14918759e-02, 7.67964947e-01}}};
// darktable src/common/colorspaces_inline_conversions.h
const Mat3d XYZ_D65_to_LMS_2006_D65{
    {{0.257085, 0.859943, -0.031061}, {-0.394427, 1.175800, 0.106423}, {0.064856, -0.076250, 0.559067}}};
const Mat3d LMS_2006_D65_to_XYZ_D65{{{1.80794659, -1.29971660, 0.34785879},
                                     {0.61783960, 0.39595453, -0.04104687},
                                     {-0.12546960, 0.20478038, 1.74274183}}};

// ---------- darktable UCS 22 (colorspaces_inline_conversions.h) ----------
constexpr double L_STAR_RANGE = static_cast<double>(2.098883786377f);  // darktable defines both as float
constexpr double L_STAR_UPPER = static_cast<double>(2.09885f);
inline double Y_to_L_star(double Y) {
    const double Yh = std::pow(Y, 0.631651345306265);
    return L_STAR_RANGE * Yh / (Yh + 1.12426773749357);
}
inline double L_star_to_Y(double L) {
    return std::pow(1.12426773749357 * L / (L_STAR_RANGE - L), 1.5831518565279648);
}

// xyY_to_dt_UCS_UV
inline void xy_to_UV(double x, double y, double out[2]) {
    double U = -0.783941002840055 * x + 0.277512987809202 * y + 0.153836578598858;
    double V = 0.745273540913283 * x - 0.205375866083878 * y - 0.165478376301988;
    const double D = 0.318707282433486 * x + 2.16743692732158 * y + 0.291320554395942;
    const double div = D >= 0 ? jmax(FLT_MIN_D, D) : jmin(-FLT_MIN_D, D);
    U /= div;
    V /= div;
    const double Us = 1.39656225667 * U / (std::fabs(U) + 1.49217352929);
    const double Vs = 1.4513954287 * V / (std::fabs(V) + 1.52488637914);
    out[0] = -1.124983854323892 * Us - 0.980483721769325 * Vs;
    out[1] = 1.86323315098672 * Us + 1.971853092390862 * Vs;
}

// darktable_ucs_22_helpers.h: Delta_H, dt_UCS_22_build_gamut_LUT (stores M^2 per hue)
inline double Delta_H(double a, double b) {
    double d = a - b;
    d += d < -M_PI_F ? DT_2PI_F : 0;
    d -= d > M_PI_F ? DT_2PI_F : 0;
    return d;
}
// Round to nearest integer, ties toward +inf
inline double jsRound(double v) {
    const double r = std::floor(v);
    return (v - r >= 0.5) ? r + 1 : r;
}

struct Constants {
    Mat3d workIn, workOut, rgbToXyz65, inM, outM;
    double gamutLut[LUT_ELEM];
};

void buildGamutLUT(const Mat3d& M /* RGB -> XYZ D65 */, double lut[LUT_ELEM]) {
    double cnt[LUT_ELEM];
    for (int k = 0; k < LUT_ELEM; k++) lut[k] = cnt[k] = 0;
    const double wx = f32(D65xy[0]), wy = f32(D65xy[1]);
    auto xyOf = [&](int c, double& ox, double& oy) {
        const double X = jmax(M[0][c], 0), Y = jmax(M[1][c], 0), Z = jmax(M[2][c], 0);
        const double s = X + Y + Z;
        ox = X / s;
        oy = Y / s;
    };
    double rx, ry, gx, gy, bx, by;
    xyOf(0, rx, ry);
    xyOf(1, gx, gy);
    xyOf(2, bx, by);
    const double hr = std::atan2(ry - wy, rx - wx), hg = std::atan2(gy - wy, gx - wx),
                 hb = std::atan2(by - wy, bx - wx);
    double uv[2];
    const int N = 50 * LUT_ELEM;
    for (int i = 0; i < N; i++) {
        const double angle = -M_PI_F + static_cast<double>(i) / N * DT_2PI_F;
        const double ta = std::tan(angle);
        const double t1 = Delta_H(angle, hb) / Delta_H(hr, hb);
        const double t2 = Delta_H(angle, hr) / Delta_H(hg, hr);
        const double t3 = Delta_H(angle, hg) / Delta_H(hb, hg);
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
        xy_to_UV(x, y, uv);
        const double hue = std::atan2(uv[1], uv[0]);
        const double fidx = jsRound((LUT_ELEM - 1) * (hue + M_PI_F) / DT_2PI_F);
        if (!(fidx == fidx)) continue;  // a NaN index writes nothing
        int idx = static_cast<int>(fidx);
        if (idx < 0) idx += LUT_ELEM;
        if (idx >= LUT_ELEM) idx -= LUT_ELEM;
        lut[idx] += uv[0] * uv[0] + uv[1] * uv[1];
        cnt[idx] += 1;
    }
    for (int k = 0; k < LUT_ELEM; k++) lut[k] /= jmax(1, cnt[k]);
}

const Constants& constants() {
    static const Constants k = [] {
        Constants c{};
        c.workIn = roundM(lcmsRgbToXyzD50(D65xy, REC2020_PRIM));  // work_profile->matrix_in
        c.workOut = roundM(inv33(c.workIn));                      // work_profile->matrix_out (mat3SSEinv)
        // process(): input_matrix = XYZ_D65_to_LMS_2006 * CAT16(D50->D65) * matrix_in
        c.rgbToXyz65 = mul33(XYZ_D50_to_D65_CAT16, c.workIn);
        c.inM = mul33(XYZ_D65_to_LMS_2006_D65, c.rgbToXyz65);
        // output_matrix = matrix_out * CAT16(D65->D50)
        c.outM = mul33(c.workOut, XYZ_D65_to_D50_CAT16);
        buildGamutLUT(c.rgbToXyz65, c.gamutLut);
        return c;
    }();
    return k;
}

// darktable_ucs_22_helpers.h: lookup_gamut (indexes with LUT_ELEM, the builder with LUT_ELEM-1; that
// mismatch is in the reference and is kept)
inline double lookupGamut(const double* lut, double hue) {
    const double xt = LUT_ELEM * (hue + M_PI_F) / DT_2PI_F;
    const double xp = std::floor(xt), xn = std::ceil(xt);
    const int xi = toInt32(xp) & (LUT_ELEM - 1), xii = toInt32(xn) & (LUT_ELEM - 1);
    const double y0 = lut[xi];
    if (xi == xii) return y0;
    const double a = xt - xp;
    if (a == 0) return y0;
    if (a == 1) return lut[xii];
    return (lut[xii] - y0) * a + y0;  // mixf
}
inline double softClip(double x, double s, double h) {
    const double n = h - s;
    return x > s ? s + (1 - std::exp(-(x - s) / n)) * n : x;
}

constexpr double D65_r = 0.21902143, D65_g = 0.54371398;  // Yrg white (Yrg_to_Ych)
constexpr double HK = 1.33654221029386;

// colorspaces_inline_conversions.h Ych_to_gradingRGB (Ych_to_Yrg -> Yrg_to_LMS -> LMS_to_gradingRGB)
Vec3d Ych_to_gradingRGB(double Y, double c, double cos_h, double sin_h) {
    const double r = c * cos_h + D65_r, g = c * sin_h + D65_g, b = 1 - r - g;
    const double l = 0.95 * r + 0.38 * g, m = 0.05 * r + 0.62 * g + 0.03 * b, s = 0.97 * b;
    const double den = 0.68990272 * l + 0.34832189 * m;
    const double a = den == 0 ? 0 : Y / den;
    const double L = l * a, M = m * a, S = s * a;
    return {1.08771930 * L - 0.66666667 * M + 0.02061856 * S, -0.0877193 * L + 1.66666667 * M - 0.05154639 * S,
            1.03092784 * S};
}
// colorbalancergb.c: #define CONVENTIONAL_DEG_TO_YRG_RAD(x) (deg2radf(x + ANGLE_SHIFT)), ANGLE_SHIFT -30
Vec3d wheelRGB(double C, double Hdeg) {
    const double h = (Hdeg - 30) * kPi / 180;
    return Ych_to_gradingRGB(1, C, std::cos(h), std::sin(h));
}

inline double dot3(const double o[3], const Vec3d& v) { return o[0] * v[0] + o[1] * v[1] + o[2] * v[2]; }
// pow with C semantics: pow(1, +-inf) = 1 (midtones_Y = -1 gives an infinite exponent)
inline double cpow(double x, double y) { return x == 1 ? 1 : std::pow(x, y); }

}  // namespace

const DtProfileMatrices& darktableProfile(DtProfile p) {
    // darktable src/common/colorspaces.c sRGB_Primaries, P3_Primaries, Adobe_Primaries, Rec2020_Primaries
    static const std::array<DtProfileMatrices, 4> k = [] {
        const double prims[4][3][2] = {{{0.708, 0.292}, {0.17, 0.797}, {0.131, 0.046}},
                                       {{0.64, 0.33}, {0.30, 0.60}, {0.15, 0.06}},
                                       {{0.680, 0.320}, {0.265, 0.690}, {0.150, 0.060}},
                                       {{0.64, 0.33}, {0.21, 0.71}, {0.15, 0.06}}};
        std::array<DtProfileMatrices, 4> m{};
        for (int i = 0; i < 4; i++) {
            m[i].rgbToXyzD50 = roundM(lcmsRgbToXyzD50(D65xy, prims[i]));
            m[i].xyzD50ToRgb = roundM(inv33(m[i].rgbToXyzD50));
        }
        return m;
    }();
    return k[static_cast<int>(p)];
}

const Mat3d& workingRgbToXyzD50() { return constants().workIn; }
const Mat3d& workingXyzD50ToRgb() { return constants().workOut; }

namespace colorbalance {

bool isNeutral(const Params& p) {
    const Params d{};
    return p.hue_angle == d.hue_angle && p.vibrance == d.vibrance && p.contrast == d.contrast &&
           p.chroma_global == d.chroma_global && p.saturation_global == d.saturation_global &&
           p.brilliance_global == d.brilliance_global && p.global_Y == d.global_Y && p.global_C == d.global_C &&
           p.global_H == d.global_H && p.shadows_Y == d.shadows_Y && p.shadows_C == d.shadows_C &&
           p.shadows_H == d.shadows_H && p.midtones_Y == d.midtones_Y && p.midtones_C == d.midtones_C &&
           p.midtones_H == d.midtones_H && p.highlights_Y == d.highlights_Y && p.highlights_C == d.highlights_C &&
           p.highlights_H == d.highlights_H && p.chroma_shadows == d.chroma_shadows &&
           p.chroma_midtones == d.chroma_midtones && p.chroma_highlights == d.chroma_highlights &&
           p.saturation_shadows == d.saturation_shadows && p.saturation_midtones == d.saturation_midtones &&
           p.saturation_highlights == d.saturation_highlights && p.brilliance_shadows == d.brilliance_shadows &&
           p.brilliance_midtones == d.brilliance_midtones && p.brilliance_highlights == d.brilliance_highlights &&
           p.shadows_weight == d.shadows_weight && p.highlights_weight == d.highlights_weight &&
           p.mask_grey_fulcrum == d.mask_grey_fulcrum && p.white_fulcrum == d.white_fulcrum &&
           p.grey_fulcrum == d.grey_fulcrum;
}

Prepared prepare(const Params& p) {
    const Constants& K = constants();
    Prepared P{};
    P.chroma = p.chroma_global;
    P.vib = p.vibrance;
    P.vibAbs = std::fabs(p.vibrance);
    P.satA = jmax(1 + p.saturation_global, 0);
    P.brilB = jmax(1 + p.brilliance_global, 0);
    P.gamutLut = K.gamutLut;
    P.Lw = Y_to_L_star(std::pow(2, p.white_fulcrum));  // L_white = Y_to_dt_UCS_L_star(exp2f(white_fulcrum))
    P.inM = K.inM;
    P.outM = K.outM;

    // ---- colorbalancergb.c commit_params() ----
    P.chromaR = {p.chroma_shadows, p.chroma_midtones, p.chroma_highlights};
    P.satR = {p.saturation_shadows, p.saturation_midtones, p.saturation_highlights};
    P.brilR = {p.brilliance_shadows, p.brilliance_midtones, p.brilliance_highlights};
    P.satG = p.saturation_global;
    P.brilG = p.brilliance_global;
    bool perRange = false;
    for (int i = 0; i < 3; i++) perRange = perRange || P.chromaR[i] != 0 || P.satR[i] != 0 || P.brilR[i] != 0;

    // measure the grading RGB of a pure white
    const Vec3d norm = Ych_to_gradingRGB(1, 0, 1, 0);
    const Vec3d gl = wheelRGB(p.global_C, p.global_H);
    const Vec3d sh = wheelRGB(p.shadows_C, p.shadows_H);
    const Vec3d hi = wheelRGB(p.highlights_C, p.highlights_H);
    const Vec3d mi = wheelRGB(p.midtones_C, p.midtones_H);
    for (int c = 0; c < 3; c++) {
        P.global[c] = (gl[c] - norm[c]) + norm[c] * p.global_Y;
        P.shadows[c] = 1 + (sh[c] - norm[c]) + p.shadows_Y;
        P.highlights[c] = 1 + (hi[c] - norm[c]) + p.highlights_Y;
        P.midtones[c] = 1 / (1 + (mi[c] - norm[c]));
    }
    P.midtonesY = 1 / (1 + p.midtones_Y);
    P.wf = std::pow(2, p.white_fulcrum);  // d->white_fulcrum = exp2f(p->white_fulcrum)
    P.sw = 2 + p.shadows_weight * 2;
    P.hw = 2 + p.highlights_weight * 2;
    P.mw = (P.sw * P.sw) * (P.hw * P.hw) / (P.sw * P.sw + P.hw * P.hw);
    P.mgf = std::pow(p.mask_grey_fulcrum, 0.4101205819200422);
    P.contrast = 1 + p.contrast;
    P.grey = p.grey_fulcrum;
    const double ha = p.hue_angle * kPi / 180;  // deg2radf
    P.hcos = std::cos(ha);
    P.hsin = std::sin(ha);

    // fast-path flags: a wheel with chroma 0 has no hue, so H alone never activates it
    const bool shadowsOn = p.shadows_Y != 0 || p.shadows_C != 0;
    const bool highlightsOn = p.highlights_Y != 0 || p.highlights_C != 0;
    P.slope = shadowsOn || highlightsOn;
    P.offset = p.global_Y != 0 || p.global_C != 0;
    P.power = p.midtones_C != 0;
    P.powerY = p.midtones_Y != 0;
    P.contrastOn = p.contrast != 0;
    P.rgbOps = P.offset || P.slope || P.power;
    // the Yrg pass also runs after any grading-RGB op: its Y power clamps negative luminance to 0
    // (powf(MAX(Y / white_fulcrum, 0), midtones_Y)), which an offset or a slope can produce
    P.yOps = P.powerY || P.contrastOn || P.rgbOps;
    P.masks = perRange || P.slope;
    P.hue = p.hue_angle != 0;
    return P;
}

namespace {
// colorbalancergb.c opacity_masks(): writes [alpha (shadows), gamma (mid-tones), beta (highlights)]
inline void opacityMasks(double x, const Prepared& P, double OP[3]) {
    const double x_offset = x - P.mgf;
    const double x_offset_norm = x_offset / P.mgf;
    const double alpha = 1 / (1 + std::exp(x_offset_norm * P.sw));
    const double beta = 1 / (1 + std::exp(-x_offset_norm * P.hw));
    const double ac = 1 - alpha, bc = 1 - beta;
    OP[0] = alpha;
    OP[1] = std::exp(-(x_offset * x_offset) * P.mw / 4) * (ac * ac) * (bc * bc) * 8;
    OP[2] = beta;
}
inline double sgn(double v) { return v < 0 ? -1 : 1; }
}  // namespace

Vec3d apply(const Vec3d& rgb, const Prepared& P) {
    const double L_WHITE = P.Lw;
    double OP[3] = {0, 0, 0};
    // clip pipeline RGB
    const double R = jmax(rgb[0], 0), G = jmax(rgb[1], 0), B = jmax(rgb[2], 0);
    const Mat3d& M = P.inM;
    // -> CIE 2006 LMS D65
    double L = M[0][0] * R + M[0][1] * G + M[0][2] * B;
    double Mm = M[1][0] * R + M[1][1] * G + M[1][2] * B;
    double S = M[2][0] * R + M[2][1] * G + M[2][2] * B;

    // LMS_to_Yrg
    double Y = 0.68990272 * L + 0.34832189 * Mm;
    const double sum = L + Mm + S;
    double l = 0, m = 0, s = 0;
    if (sum != 0) {
        l = L / sum;
        m = Mm / sum;
        s = S / sum;
    }
    double r = 1.08771930 * l - 0.66666667 * m + 0.02061856 * s;
    double g = -0.0877193 * l + 1.66666667 * m - 0.05154639 * s;
    // Yrg_to_Ych
    const double rr = r - D65_r, gg = g - D65_g;
    double c = std::sqrt(gg * gg + rr * rr);
    double cos_h = c != 0 ? rr / c : 1;
    double sin_h = c != 0 ? gg / c : 0;
    Y = jmax(Y, 0);

    // opacities for luma masks (process(): powf(Ych[0], 0.4101205819200422f), centre middle grey in 50 %)
    if (P.masks) opacityMasks(std::pow(Y, 0.4101205819200422), P, OP);
    // hue shift, done before the chroma steps so the gamut check runs at the output hue (process())
    if (P.hue) {
        const double ch = cos_h, sh = sin_h;
        cos_h = P.hcos * ch + -P.hsin * sh;
        sin_h = P.hsin * ch + P.hcos * sh;
    }

    // linear chroma + vibrance (scene-referred Yrg chroma)
    const double vib = P.vib * (1 - std::pow(c, P.vibAbs));
    if (P.masks)
        c *= jmax(1 + (P.chroma + dot3(OP, P.chromaR)) + vib, 0);
    else
        c *= jmax(1 + P.chroma + vib, 0);

    // gamut_check_Yrg
    {
        r = c * cos_h + D65_r;
        g = c * sin_h + D65_g;
        double maxc = c;
        if (r < 0) maxc = jmin(-D65_r / cos_h, maxc);
        if (g < 0) maxc = jmin(-D65_g / sin_h, maxc);
        if (r + g > 1) maxc = jmin((1 - D65_r - D65_g) / (cos_h + sin_h), maxc);
        c = maxc;
    }
    // Ych_to_Yrg, Yrg_to_LMS
    r = c * cos_h + D65_r;
    g = c * sin_h + D65_g;
    {
        const double b = 1 - r - g;
        l = 0.95 * r + 0.38 * g;
        m = 0.05 * r + 0.62 * g + 0.03 * b;
        s = 0.97 * b;
        const double den = 0.68990272 * l + 0.34832189 * m;
        const double a = den == 0 ? 0 : Y / den;
        L = l * a;
        Mm = m * a;
        S = s * a;
    }

    // ---- 4-way colour balance in grading RGB, then Y power and contrast (process()) ----
    // Each sub-step is skipped when it is an identity.
    if (P.rgbOps) {
        // LMS_to_gradingRGB
        double gR = 1.08771930 * L - 0.66666667 * Mm + 0.02061856 * S;
        double gG = -0.0877193 * L + 1.66666667 * Mm - 0.05154639 * S;
        double gB = 1.03092784 * S;
        if (P.offset) {  // global: offset
            gR += P.global[0];
            gG += P.global[1];
            gB += P.global[2];
        }
        if (P.slope) {  // highlights, shadows: 2 slopes with masking
            const Vec3d& sh = P.shadows;
            const Vec3d& hi = P.highlights;
            const double a0 = OP[0], b0 = OP[2], ac = 1 - a0, bc = 1 - b0;
            gR *= bc * (ac + a0 * sh[0]) + b0 * hi[0];
            gG *= bc * (ac + a0 * sh[1]) + b0 * hi[1];
            gB *= bc * (ac + a0 * sh[2]) + b0 * hi[2];
        }
        if (P.power) {  // mid-tones: per-channel power around the white fulcrum, sign kept
            const Vec3d& mt = P.midtones;
            const double wf = P.wf;
            gR = sgn(gR) * cpow(std::fabs(gR) / wf, mt[0]) * wf;
            gG = sgn(gG) * cpow(std::fabs(gG) / wf, mt[1]) * wf;
            gB = sgn(gB) * cpow(std::fabs(gB) / wf, mt[2]) * wf;
        }
        // gradingRGB_to_LMS
        L = 0.95 * gR + 0.38 * gG;
        Mm = 0.05 * gR + 0.62 * gG + 0.03 * gB;
        S = 0.97 * gB;
    }
    if (P.yOps) {
        // LMS_to_Yrg
        double Yg = 0.68990272 * L + 0.34832189 * Mm;
        const double su = L + Mm + S;
        l = 0;
        m = 0;
        s = 0;
        if (su != 0) {
            l = L / su;
            m = Mm / su;
            s = S / su;
        }
        r = 1.08771930 * l - 0.66666667 * m + 0.02061856 * s;
        g = -0.0877193 * l + 1.66666667 * m - 0.05154639 * s;
        // Y mid-tones power (gamma), Y fulcrumed contrast
        if (P.powerY)
            Yg = cpow(jmax(Yg / P.wf, 0), P.midtonesY) * P.wf;
        else
            Yg = jmax(Yg, 0);  // exponent 1: only the clamp remains
        if (P.contrastOn) Yg = P.grey * std::pow(Yg / P.grey, P.contrast);
        // Yrg_to_LMS
        const double bb = 1 - r - g;
        l = 0.95 * r + 0.38 * g;
        m = 0.05 * r + 0.62 * g + 0.03 * bb;
        s = 0.97 * bb;
        const double dn = 0.68990272 * l + 0.34832189 * m;
        const double aa = dn == 0 ? 0 : Yg / dn;
        L = l * aa;
        Mm = m * aa;
        S = s * aa;
    }
    // LMS_to_XYZ
    const Mat3d& LX = LMS_2006_D65_to_XYZ_D65;
    double X = jmax(LX[0][0] * L + LX[0][1] * Mm + LX[0][2] * S, 0);
    double YY = jmax(LX[1][0] * L + LX[1][1] * Mm + LX[1][2] * S, 0);
    double Z = jmax(LX[2][0] * L + LX[2][1] * Mm + LX[2][2] * S, 0);

    // ---- perceptual saturation / brilliance, darktable UCS 22 ----
    // dt_D65_XYZ_to_xyY
    const double xs = X + YY + Z;
    double x = xs > 0 ? X / xs : f32(D65xy[0]);
    double y = xs > 0 ? YY / xs : f32(D65xy[1]);
    // xyY_to_dt_UCS_JCH
    double uv[2];
    xy_to_UV(x, y, uv);
    const double Ls = Y_to_L_star(YY);
    const double M2 = uv[0] * uv[0] + uv[1] * uv[1];
    double J = Ls / L_WHITE;
    double C = 15.932993652962535 * std::pow(Ls, 0.6523997524738018) * std::pow(M2, 0.6007557017508491) / L_WHITE;
    const double H = std::atan2(uv[1], uv[0]);
    // dt_UCS_JCH_to_HCB
    double Bh = J * (std::pow(C, HK) + 1);
    double Ch = C;

    const double radius = std::sqrt(Ch * Ch + Bh * Bh);
    const double sin_T = radius > 0 ? Ch / radius : 0;
    const double cos_T = radius > 0 ? Bh / radius : 0;
    const double Pp = jmax(FLT_MIN_D, Ch);
    const double W = sin_T * Ch + cos_T * Bh;
    const double max_a = std::sqrt(Pp * Pp + W * W) / Pp;
    double satA = P.satA, brilB = P.brilB;
    if (P.masks) {
        satA = jmax(1 + P.satG + dot3(OP, P.satR), 0);
        brilB = jmax(1 + P.brilG + dot3(OP, P.brilR), 0);
    }
    const double sa = softClip(satA, 0.5 * max_a, max_a);
    const double P_prime = (sa - 1) * Pp;
    const double W_prime = std::sqrt(Pp * Pp * (1 - sa * sa) + W * W) * brilB;
    Ch = jmax(cos_T * P_prime + sin_T * W_prime, 0);
    Bh = jmax(-sin_T * P_prime + cos_T * W_prime, 0);
    // dt_UCS_HCB_to_JCH
    J = Bh / (std::pow(Ch, HK) + 1);
    C = Ch;

    // gamut mapping against the working (Rec2020) gamut
    const double maxM2 = lookupGamut(P.gamutLut, H);
    const double maxC =
        15.932993652962535 * std::pow(J * L_WHITE, 0.6523997524738018) * std::pow(maxM2, 0.6007557017508491) / L_WHITE;
    const double Bb = J * (std::pow(maxC, HK) + 1);
    const double Sb = Bb > 0 ? maxC / Bb : 0;
    double Sat = Bh > 0 ? Ch / Bh : 0;
    Sat = softClip(Sat, 0.8 * Sb, Sb);
    // dt_UCS_HSB_to_JCH
    C = Sat * Bh;
    J = Bh / (std::pow(C, HK) + 1);

    // dt_UCS_JCH_to_xyY
    const double Lj = J * L_WHITE;  // CLAMPF(a, mn, mx) = a >= mn ? (a <= mx ? a : mx) : mn
    const double Lst = Lj >= 0 ? (Lj <= L_STAR_UPPER ? Lj : L_STAR_UPPER) : 0;
    const double Mc =
        Lst != 0 ? std::pow(C * L_WHITE / (15.932993652962535 * std::pow(Lst, 0.6523997524738018)), 0.8322850678616855)
                 : 0;
    const double Up = Mc * std::cos(H), Vp = Mc * std::sin(H);
    const double Us = -5.037522385190711 * Up - 2.504856328185843 * Vp;
    const double Vs = 4.760029407436461 * Up + 2.874012963239247 * Vp;
    const double U = -1.49217352929 * Us / (std::fabs(Us) - 1.39656225667);
    const double V = -1.52488637914 * Vs / (std::fabs(Vs) - 1.4513954287);
    const double xD = 0.167171472114775 * U + 0.141299802443708 * V - 0.00801531300850582;
    const double yD = -0.150959086409163 * U - 0.155185060382272 * V - 0.00843312433578007;
    const double dD = 0.940254742367256 * U + 1.0 * V - 0.0256325967652889;
    const double div = dD >= 0 ? jmax(FLT_MIN_D, dD) : jmin(-FLT_MIN_D, dD);
    x = xD / div;
    y = yD / div;
    const double Yo = L_star_to_Y(Lst);
    // dt_xyY_to_XYZ
    if (y == 0) {
        X = 0;
        YY = 0;
        Z = 0;
    } else {
        X = Yo * x / y;
        YY = Yo;
        Z = Yo * (1 - x - y) / y;
    }

    // back to pipeline RGB, clip negatives
    const Mat3d& o = P.outM;
    return {jmax(o[0][0] * X + o[0][1] * YY + o[0][2] * Z, 0), jmax(o[1][0] * X + o[1][1] * YY + o[1][2] * Z, 0),
            jmax(o[2][0] * X + o[2][1] * YY + o[2][2] * Z, 0)};
}

color::Vec3 apply(color::Vec3 rgb, const Prepared& prepared) {
    const Vec3d o = colorbalance::apply(Vec3d{rgb[0], rgb[1], rgb[2]}, prepared);
    return {static_cast<float>(o[0]), static_cast<float>(o[1]), static_cast<float>(o[2])};
}

}  // namespace colorbalance
}  // namespace tonemap::look
