// darktable filmic rgb (v7 colour science, spline v3), CPU reference. Sources: tonemap/tonemappers/FilmicRgb.h.
#include "tonemap/tonemappers/FilmicRgb.h"

#include <cmath>

#include "tonemap/look/ColorBalanceRgb.h"  // darktable's profile matrices (lcms, float-rounded)

namespace tonemap::tonemappers::filmic {
namespace {

constexpr float SAFETY_MARGIN = 0.01f;
constexpr int ORDER_4 = 5;
constexpr int ORDER_3 = 4;

// glib macros
inline float CLAMP(float x, float lo, float hi) { return x > hi ? hi : (x < lo ? lo : x); }
inline float MIN(float a, float b) { return a < b ? a : b; }
inline float MAX(float a, float b) { return a > b ? a : b; }
// darktable common/math.h
inline float CLAMPF(float a, float mn, float mx) { return a >= mn ? (a <= mx ? a : mx) : mn; }
inline float clamp_simd(float x) { return std::fmin(std::fmax(x, 0.0f), 1.0f); }
inline float sqf(float x) { return x * x; }

// gaussian_elimination.h: gauss_make_triangular + gauss_solve_triangular (Späth, "Numerik")
bool gaussSolve(double* A, double* b, int n) {
    int p[ORDER_4];
    p[n - 1] = n - 1;
    for (int k = 0; k < n; ++k) {
        int m = k;
        for (int i = k + 1; i < n; ++i)
            if (std::fabs(A[k + n * i]) > std::fabs(A[k + n * m])) m = i;
        p[k] = m;
        const double t1 = A[k + n * m];
        A[k + n * m] = A[k + n * k];
        A[k + n * k] = t1;
        if (t1 == 0) return false;
        for (int i = k + 1; i < n; ++i) A[k + n * i] /= -t1;
        if (k != m)
            for (int i = k + 1; i < n; ++i) {
                const double t2 = A[i + n * m];
                A[i + n * m] = A[i + n * k];
                A[i + n * k] = t2;
            }
        for (int j = k + 1; j < n; ++j)
            for (int i = k + 1; i < n; ++i) A[i + n * j] += A[k + j * n] * A[i + k * n];
    }
    for (int k = 0; k < n - 1; ++k) {
        const int m = p[k];
        const double t = b[m];
        b[m] = b[k];
        b[k] = t;
        for (int i = k + 1; i < n; ++i) b[i] += A[k + n * i] * t;
    }
    for (int k = n - 1; k > 0; --k) {
        b[k] /= A[k + n * k];
        const double t = b[k];
        for (int i = 0; i < k; ++i) b[i] -= A[k + n * i] * t;
    }
    b[0] /= A[0];
    return true;
}

// dt_iop_filmic_rgb_compute_spline, spline v3 branch
Spline computeSpline(const Params& p, float outputPower) {
    Spline s{};
    float grey_display;
    if (p.customGrey)
        grey_display = std::pow(CLAMP(p.greyPointTarget, p.blackPointTarget, p.whitePointTarget) / 100.0f,
                                1.0f / outputPower);
    else
        grey_display = std::pow(0.1845f, 1.0f / outputPower);

    const float white_source = p.whitePointSource;
    const float black_source = p.blackPointSource;
    const float dynamic_range = white_source - black_source;
    const float black_log = 0.0f;
    const float grey_log = std::fabs(p.blackPointSource) / dynamic_range;
    const float white_log = 1.0f;
    const float black_display = std::pow(CLAMP(p.blackPointTarget, 0.0f, p.greyPointTarget) / 100.0f, 1.0f / outputPower);
    const float white_display = std::pow(std::fmax(p.whitePointTarget, p.greyPointTarget) / 100.0f, 1.0f / outputPower);

    const float balance = CLAMP(p.balance, -50.0f, 50.0f) / 100.0f;
    const float hardness = outputPower;
    const float latitude = CLAMP(p.latitude, 0.0f, 100.0f) / 100.0f;
    const float slope = p.contrast * dynamic_range / 8.0f;
    float min_contrast = 1.0f;
    min_contrast = std::fmax(min_contrast, (white_display - grey_display) / (white_log - grey_log));
    min_contrast = std::fmax(min_contrast, (grey_display - black_display) / (grey_log - black_log));
    min_contrast += SAFETY_MARGIN;
    float contrast = slope / (hardness * std::pow(grey_display, hardness - 1.0f));
    contrast = CLAMP(contrast, min_contrast, 100.0f);

    const float linear_intercept = grey_display - (contrast * grey_log);
    const float xmin = (black_display + SAFETY_MARGIN * (white_display - black_display) - linear_intercept) / contrast;
    const float xmax = (white_display - SAFETY_MARGIN * (white_display - black_display) - linear_intercept) / contrast;
    float toe_log = (1.0f - latitude) * grey_log + latitude * xmin;
    float shoulder_log = (1.0f - latitude) * grey_log + latitude * xmax;
    const float balance_correction =
        (balance > 0.0f) ? 2.0f * balance * (shoulder_log - grey_log) : 2.0f * balance * (grey_log - toe_log);
    toe_log -= balance_correction;
    shoulder_log -= balance_correction;
    toe_log = std::fmax(toe_log, xmin);
    shoulder_log = MIN(shoulder_log, xmax);
    const float toe_display = (toe_log * contrast + linear_intercept);
    const float shoulder_display = (shoulder_log * contrast + linear_intercept);

    s.x[0] = black_log;
    s.x[1] = toe_log;
    s.x[2] = grey_log;
    s.x[3] = shoulder_log;
    s.x[4] = white_log;
    s.y[0] = black_display;
    s.y[1] = toe_display;
    s.y[2] = grey_display;
    s.y[3] = shoulder_display;
    s.y[4] = white_display;
    s.latitudeMin = s.x[1];
    s.latitudeMax = s.x[3];
    s.type[0] = p.shadows;
    s.type[1] = p.highlights;

    const double Tl = s.x[1], Tl2 = Tl * Tl, Tl3 = Tl2 * Tl, Tl4 = Tl3 * Tl;
    const double Sl = s.x[3], Sl2 = Sl * Sl, Sl3 = Sl2 * Sl, Sl4 = Sl3 * Sl;

    s.M2[2] = contrast;
    s.M1[2] = s.y[1] - s.M2[2] * s.x[1];
    s.M3[2] = 0.f;
    s.M4[2] = 0.f;
    s.M5[2] = 0.f;

    if (p.shadows == Curve::Hard) {
        double A0[ORDER_4 * ORDER_4] = {0., 0., 0., 0., 1.,
                                        0., 0., 0., 1., 0.,
                                        Tl4, Tl3, Tl2, Tl, 1.,
                                        4. * Tl3, 3. * Tl2, 2. * Tl, 1., 0.,
                                        12. * Tl2, 6. * Tl, 2., 0., 0.};
        double b0[ORDER_4] = {s.y[0], 0., s.y[1], s.M2[2], 0.};
        gaussSolve(A0, b0, ORDER_4);
        s.M5[0] = float(b0[0]);
        s.M4[0] = float(b0[1]);
        s.M3[0] = float(b0[2]);
        s.M2[0] = float(b0[3]);
        s.M1[0] = float(b0[4]);
    } else if (p.shadows == Curve::Soft) {
        double A0[ORDER_3 * ORDER_3] = {0., 0., 0., 1.,
                                        Tl3, Tl2, Tl, 1.,
                                        3. * Tl2, 2. * Tl, 1., 0.,
                                        6. * Tl, 2., 0., 0.};
        double b0[ORDER_3] = {s.y[0], s.y[1], s.M2[2], 0.};
        gaussSolve(A0, b0, ORDER_3);
        s.M5[0] = 0.0f;
        s.M4[0] = float(b0[0]);
        s.M3[0] = float(b0[1]);
        s.M2[0] = float(b0[2]);
        s.M1[0] = float(b0[3]);
    } else {
        const float P1[2] = {black_log, black_display};
        const float P0[2] = {toe_log, toe_display};
        const float x = P0[0] - P1[0];
        const float y = P0[1] - P1[1];
        const float g = contrast;
        const float b = g / (2.f * y) + (std::sqrt(sqf(x * g / y + 1.f) - 4.f) - 1.f) / (2.f * x);
        const float c = y / g * (b * sqf(x) + x) / (b * sqf(x) + x - (y / g));
        const float a = c * g;
        s.M1[0] = a;
        s.M2[0] = b;
        s.M3[0] = c;
        s.M4[0] = toe_display;
    }

    if (p.highlights == Curve::Soft) {
        double A1[ORDER_3 * ORDER_3] = {1., 1., 1., 1.,
                                        Sl3, Sl2, Sl, 1.,
                                        3. * Sl2, 2. * Sl, 1., 0.,
                                        6. * Sl, 2., 0., 0.};
        double b1[ORDER_3] = {s.y[4], s.y[3], s.M2[2], 0.};
        gaussSolve(A1, b1, ORDER_3);
        s.M5[1] = 0.0f;
        s.M4[1] = float(b1[0]);
        s.M3[1] = float(b1[1]);
        s.M2[1] = float(b1[2]);
        s.M1[1] = float(b1[3]);
    } else if (p.highlights == Curve::Hard) {
        double A1[ORDER_4 * ORDER_4] = {1., 1., 1., 1., 1.,
                                        4., 3., 2., 1., 0.,
                                        Sl4, Sl3, Sl2, Sl, 1.,
                                        4. * Sl3, 3. * Sl2, 2. * Sl, 1., 0.,
                                        12. * Sl2, 6. * Sl, 2., 0., 0.};
        double b1[ORDER_4] = {s.y[4], 0., s.y[3], s.M2[2], 0.};
        gaussSolve(A1, b1, ORDER_4);
        s.M5[1] = float(b1[0]);
        s.M4[1] = float(b1[1]);
        s.M3[1] = float(b1[2]);
        s.M2[1] = float(b1[3]);
        s.M1[1] = float(b1[4]);
    } else {
        const float P1[2] = {white_log, white_display};
        const float P0[2] = {shoulder_log, shoulder_display};
        const float x = P1[0] - P0[0];
        const float y = P1[1] - P0[1];
        const float g = contrast;
        const float b = g / (2.f * y) + (std::sqrt(sqf(x * g / y + 1.f) - 4.f) - 1.f) / (2.f * x);
        const float c = y / g * (b * sqf(x) + x) / (b * sqf(x) + x - (y / g));
        const float a = c * g;
        s.M1[1] = a;
        s.M2[1] = b;
        s.M3[1] = c;
        s.M4[1] = shoulder_display;
    }
    return s;
}

// filmic_spline
float filmicSpline(const Spline& s, float x) {
    if (x < s.latitudeMin) {
        if (s.type[0] == Curve::Hard) return s.M1[0] + x * (s.M2[0] + x * (s.M3[0] + x * (s.M4[0] + x * s.M5[0])));
        if (s.type[0] == Curve::Soft) return s.M1[0] + x * (s.M2[0] + x * (s.M3[0] + x * s.M4[0]));
        const float xi = s.latitudeMin - x;
        const float rat = xi * (xi * s.M2[0] + 1.f);
        return s.M4[0] - s.M1[0] * rat / (rat + s.M3[0]);
    }
    if (x > s.latitudeMax) {
        if (s.type[1] == Curve::Hard) return s.M1[1] + x * (s.M2[1] + x * (s.M3[1] + x * (s.M4[1] + x * s.M5[1])));
        if (s.type[1] == Curve::Soft) return s.M1[1] + x * (s.M2[1] + x * (s.M3[1] + x * s.M4[1]));
        const float xi = x - s.latitudeMax;
        const float rat = xi * (xi * s.M2[1] + 1.f);
        return s.M4[1] + s.M1[1] * rat / (rat + s.M3[1]);
    }
    return s.M1[2] + x * s.M2[2];
}

gamut::M3 toM3(const look::Mat3d& m) {
    gamut::M3 r{};
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) r[i][j] = float(m[i][j]);
    return r;
}

using V3 = std::array<float, 3>;

}  // namespace

float autoOutputPower(const Params& p) {
    return CLAMPF(std::log(p.greyPointTarget / 100.0f) /
                      std::log(-p.blackPointSource / (p.whitePointSource - p.blackPointSource)),
                  1.0f, 10.0f);
}

bool valid(const Params& p) noexcept {
    const auto in = [](float v, float lo, float hi) { return std::isfinite(v) && v >= lo && v <= hi; };
    return in(p.greyPointSource, 0.f, 100.f) && in(p.blackPointSource, -16.f, -0.1f) &&
           in(p.whitePointSource, 0.1f, 16.f) && in(p.greyPointTarget, 1.f, 50.f) &&
           in(p.blackPointTarget, 0.f, 20.f) && in(p.whitePointTarget, 0.f, 1600.f) && in(p.outputPower, 1.f, 10.f) &&
           in(p.latitude, 0.01f, 99.f) && in(p.contrast, 0.f, 5.f) && in(p.saturation, -200.f, 200.f) &&
           in(p.balance, -50.f, 50.f) && uint32_t(p.shadows) <= 2 && uint32_t(p.highlights) <= 2;
}

Compiled compile(const Params& p, Output output) {
    Compiled c{};
    const float power = p.autoHardness ? autoOutputPower(p) : p.outputPower;
    c.greySource = p.customGrey ? p.greyPointSource / 100.0f : 0.1845f;
    c.dynamicRange = p.whitePointSource - p.blackPointSource;
    c.blackSource = p.blackPointSource;
    c.outputPower = power;
    c.spline = computeSpline(p, power);
    c.saturation = p.saturation / 100.0f;
    c.displayWhite = std::pow(c.spline.y[4], power);
    c.displayBlack = std::pow(c.spline.y[0], power);
    c.normMin = c.greySource * std::exp2(c.dynamicRange * 0.f + c.blackSource);
    c.normMax = c.greySource * std::exp2(c.dynamicRange * 1.f + c.blackSource);
    c.work = gamut::prepareRgbYrgMatrices(toM3(look::workingRgbToXyzD50()), toM3(look::workingXyzD50ToRgb()));
    const look::DtProfile prof = output == Output::DisplayP3  ? look::DtProfile::DisplayP3
                                 : output == Output::AdobeRgb ? look::DtProfile::AdobeRgb
                                                              : look::DtProfile::SRgb;
    const auto& pm = look::darktableProfile(prof);
    c.output = gamut::prepareRgbYrgMatrices(toM3(pm.rgbToXyzD50), toM3(pm.xyzD50ToRgb));
    return c;
}

FilmicGpu packGpu(const Compiled& c) {
    FilmicGpu g{};
    const Spline& s = c.spline;
    const float log[4] = {c.greySource, c.blackSource, c.dynamicRange, c.outputPower};
    const float display[4] = {c.displayBlack, c.displayWhite, c.normMin, c.normMax};
    const float toe[4] = {s.M1[0], s.M2[0], s.M3[0], s.M4[0]};
    const float shoulder[4] = {s.M1[1], s.M2[1], s.M3[1], s.M4[1]};
    const float extra[4] = {s.M5[0], s.M5[1], s.M1[2], s.M2[2]};
    const float latitude[4] = {s.latitudeMin, s.latitudeMax, c.saturation, 0.f};
    for (int i = 0; i < 4; i++) {
        g.log[i] = log[i];
        g.display[i] = display[i];
        g.toe[i] = toe[i];
        g.shoulder[i] = shoulder[i];
        g.extra[i] = extra[i];
        g.latitude[i] = latitude[i];
    }
    g.type[0] = uint32_t(s.type[0]);
    g.type[1] = uint32_t(s.type[1]);
    const auto put = [](float* dst, const gamut::M3& m) {
        for (int col = 0; col < 3; col++)
            for (int row = 0; row < 3; row++) dst[4 * col + row] = m[row][col];
        dst[15] = 1.f;
    };
    put(g.workToLms, c.work.rgbToLms);
    put(g.lmsToWork, c.work.lmsToRgb);
    put(g.outputToLms, c.output.rgbToLms);
    put(g.lmsToOutput, c.output.lmsToRgb);
    return g;
}

float curve(const Compiled& c, float x) {
    const float norm = clamp_simd((std::log2(x / c.greySource) - c.blackSource) / c.dynamicRange);
    return std::pow(CLAMP(filmicSpline(c.spline, norm), c.displayBlack, c.displayWhite), c.outputPower);
}

color::Vec3 render(const Compiled& c, color::Vec3 in) {
    // RGB_tone_mapping_v4
    V3 naive{};
    for (int k = 0; k < 3; k++) {
        float m = (std::log2(in[k] / c.greySource) - c.blackSource) / c.dynamicRange;
        m = MIN(MAX(m, 0.0f), 1.0f);  // dt_vector_clip
        m = filmicSpline(c.spline, m);
        m = CLAMP(m, 0.0f, c.displayWhite);
        naive[k] = std::pow(m, c.outputPower);
    }
    // norm_tone_mapping_v4, max RGB norm
    float norm = CLAMPF(std::fmax(std::fmax(in[0], in[1]), in[2]), c.normMin, c.normMax);
    const V3 ratios{in[0] / norm, in[1] / norm, in[2] / norm};
    norm = clamp_simd((std::log2(norm / c.greySource) - c.blackSource) / c.dynamicRange);
    norm = std::pow(CLAMP(filmicSpline(c.spline, norm), c.displayBlack, c.displayWhite), c.outputPower);
    V3 out{};
    for (int k = 0; k < 3; k++)
        out[k] = (0.5f - c.saturation) * naive[k] + (0.5f + c.saturation) * (ratios[k] * norm);

    const gamut::Ych original = gamut::rgbToYch({in[0], in[1], in[2]}, c.work.rgbToLms);
    gamut::Ych final_ = gamut::rgbToYch(out, c.work.rgbToLms);
    final_.c = std::fmin(original.c, final_.c);

    // gamut_mapping (saturation 0, output profile)
    final_.cosH = original.cosH;
    final_.sinH = original.sinH;
    final_.Y = CLAMP(final_.Y, gamut::CIE_Y_1931_to_CIE_Y_2006(c.displayBlack),
                     gamut::CIE_Y_1931_to_CIE_Y_2006(c.displayWhite));
    gamut::desaturateV4(original, final_, 0.0f);
    gamut::gamutCheckYrg(final_);
    const V3 outRgb = gamut::gamutCheckRgb(c.output, c.displayBlack, c.displayWhite, final_);
    const V3 lms = gamut::mulVec(c.output.rgbToLms, outRgb);
    const V3 work = gamut::mulVec(c.work.lmsToRgb, lms);
    return {work[0], work[1], work[2]};
}

}  // namespace tonemap::tonemappers::filmic
