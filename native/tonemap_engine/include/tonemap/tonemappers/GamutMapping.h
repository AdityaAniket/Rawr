#pragma once
// darktable's constant-hue gamut mapping in Kirk / Filmlight Yrg (CIE 2006 LMS), float, darktable's operation
// order. Used by filmic rgb (v7 colour science) and by the screen fit that ends every other tonemap.
//
// Reference: darktable commit 2dfd6bb7ca5f36bd78755192a71b6a07188ac552:
//   src/common/gamut_mapping.h (CIE_Y_1931_to_CIE_Y_2006, _clip_chroma_white_raw, _clip_chroma_white,
//     _clip_chroma_black, Ych_max_chroma_without_negatives, RGB_to_Ych, Ych_to_RGB, prepare_RGB_Yrg_matrices,
//     Ych_max_chroma);
//   src/common/colorspaces_inline_conversions.h (XYZ_D65_to_LMS_2006_D65, LMS_2006_D65_to_XYZ_D65,
//     filmlightRGB_D65_to_LMS_D65, LMS_D65_to_filmlightRGB_D65, LMS_to_Yrg, Yrg_to_LMS, Yrg_to_Ych, Ych_to_Yrg,
//     gamut_check_Yrg); src/common/chromatic_adaptation.h (XYZ_D50_to_D65_CAT16, XYZ_D65_to_D50_CAT16).
// Matrices here are row-major and applied as out = M * v (darktable's "_trans" matrices transposed back).
#include <array>
#include <cfloat>
#include <cmath>

namespace tonemap::tonemappers::gamut {

using M3 = std::array<std::array<float, 3>, 3>;
struct Ych {
    float Y, c, cosH, sinH;
};

inline constexpr M3 kXyzD65ToLms2006{{{0.257085f, 0.859943f, -0.031061f},
                                      {-0.394427f, 1.175800f, 0.106423f},
                                      {0.064856f, -0.076250f, 0.559067f}}};
inline constexpr M3 kLms2006ToXyzD65{{{1.80794659f, -1.29971660f, 0.34785879f},
                                      {0.61783960f, 0.39595453f, -0.04104687f},
                                      {-0.12546960f, 0.20478038f, 1.74274183f}}};
// filmlightRGB_D65_to_LMS_D65_trans / LMS_D65_to_filmlightRGB_D65_trans, transposed
inline constexpr M3 kGradingRgbToLms{{{0.95f, 0.38f, 0.00f}, {0.05f, 0.62f, 0.03f}, {0.00f, 0.00f, 0.97f}}};
inline constexpr M3 kLmsToGradingRgb{{{1.08771930f, -0.66666667f, 0.02061856f},
                                      {-0.0877193f, 1.66666667f, -0.05154639f},
                                      {0.f, 0.f, 1.03092784f}}};
inline constexpr M3 kXyzD50ToD65Cat16{{{9.89466254e-01f, -4.00304626e-02f, 4.40530317e-02f},
                                       {-5.40518733e-03f, 1.00666069e+00f, -1.75551955e-03f},
                                       {-4.03920992e-04f, 1.50768030e-02f, 1.30210211e+00f}}};
inline constexpr M3 kXyzD65ToD50Cat16{{{1.01085433e+00f, 4.07086103e-02f, -3.41445825e-02f},
                                       {5.42814201e-03f, 9.93581926e-01f, 1.15592039e-03f},
                                       {2.50722468e-04f, -1.14918759e-02f, 7.67964947e-01f}}};

inline constexpr float CIE_Y_1931_to_CIE_Y_2006(float x) { return 1.05785528f * x; }

inline std::array<float, 3> mulVec(const M3& m, const std::array<float, 3>& v) {
    // dt_apply_transposed_color_matrix: out[r] = T[0][r] * in[0] + T[1][r] * in[1] + T[2][r] * in[2]
    return {m[0][0] * v[0] + m[0][1] * v[1] + m[0][2] * v[2], m[1][0] * v[0] + m[1][1] * v[1] + m[1][2] * v[2],
            m[2][0] * v[0] + m[2][1] * v[1] + m[2][2] * v[2]};
}
// dt_colormatrix_mul(dst, m1, m2) = m1 * m2, float sums in darktable's order
inline M3 mul(const M3& a, const M3& b) {
    M3 r{};
    for (int k = 0; k < 3; ++k)
        for (int i = 0; i < 3; ++i) {
            float sum = 0.0f;
            for (int j = 0; j < 3; j++) sum += a[k][j] * b[j][i];
            r[k][i] = sum;
        }
    return r;
}

// LMS_to_Yrg + Yrg_to_Ych
inline Ych lmsToYch(const std::array<float, 3>& LMS) {
    const float Y = 0.68990272f * LMS[0] + 0.34832189f * LMS[1];
    const float a = LMS[0] + LMS[1] + LMS[2];
    const std::array<float, 3> lms{a == 0.f ? 0.f : LMS[0] / a, a == 0.f ? 0.f : LMS[1] / a,
                                   a == 0.f ? 0.f : LMS[2] / a};
    const auto rgb = mulVec(kLmsToGradingRgb, lms);
    const float r = rgb[0] - 0.21902143f;
    const float g = rgb[1] - 0.54371398f;
    const float c = std::sqrt(g * g + r * r);  // dt_fast_hypotf(g, r)
    return {Y, c, c != 0.f ? r / c : 1.f, c != 0.f ? g / c : 0.f};
}
// Ych_to_Yrg + Yrg_to_LMS
inline std::array<float, 3> ychToLms(const Ych& in) {
    const float r = in.c * in.cosH + 0.21902143f;
    const float g = in.c * in.sinH + 0.54371398f;
    const float b = 1.f - r - g;
    const auto lms = mulVec(kGradingRgbToLms, {r, g, b});
    const float denom = (0.68990272f * lms[0] + 0.34832189f * lms[1]);
    const float a = (denom == 0.f) ? 0.f : in.Y / denom;
    return {lms[0] * a, lms[1] * a, lms[2] * a};
}
inline Ych rgbToYch(const std::array<float, 3>& rgb, const M3& rgbToLms) { return lmsToYch(mulVec(rgbToLms, rgb)); }
inline std::array<float, 3> ychToRgb(const Ych& in, const M3& lmsToRgb) { return mulVec(lmsToRgb, ychToLms(in)); }

// gamut_check_Yrg: clip chroma at constant hue and luminance to the Yrg / LMS triangle
inline void gamutCheckYrg(Ych& ych) {
    const float r = ych.c * ych.cosH + 0.21902143f;
    const float g = ych.c * ych.sinH + 0.54371398f;
    const float D65_r = 0.21902143f, D65_g = 0.54371398f;
    float max_c = ych.c;
    if (r < 0.f) max_c = std::fmin(-D65_r / ych.cosH, max_c);
    if (g < 0.f) max_c = std::fmin(-D65_g / ych.sinH, max_c);
    if (r + g > 1.f) max_c = std::fmin((1.f - D65_r - D65_g) / (ych.cosH + ych.sinH), max_c);
    ych.c = max_c;
}

// prepare_RGB_Yrg_matrices: profile RGB (D50) <-> CIE LMS 2006 D65
struct RgbLms {
    M3 rgbToLms, lmsToRgb;
};
inline RgbLms prepareRgbYrgMatrices(const M3& matrixIn, const M3& matrixOut) {
    RgbLms m;
    m.rgbToLms = mul(kXyzD65ToLms2006, mul(kXyzD50ToD65Cat16, matrixIn));
    m.lmsToRgb = mul(matrixOut, mul(kXyzD65ToD50Cat16, kLms2006ToXyzD65));
    return m;
}

inline float clipChromaWhiteRaw(const std::array<float, 3>& coeffs, float target_white, float Y, float cos_h,
                                float sin_h) {
    const float denominator_Y_coeff = coeffs[0] * (0.979381443298969f * cos_h + 0.391752577319588f * sin_h) +
                                      coeffs[1] * (0.0206185567010309f * cos_h + 0.608247422680412f * sin_h) -
                                      coeffs[2] * (cos_h + sin_h);
    const float denominator_target_term = target_white * (0.68285981628866f * cos_h + 0.482137060515464f * sin_h);
    if (denominator_Y_coeff == 0.f) return FLT_MAX;
    const float Y_asymptote = denominator_target_term / denominator_Y_coeff;
    if (Y <= Y_asymptote) return FLT_MAX;
    const float denominator = Y * denominator_Y_coeff - denominator_target_term;
    const float numerator =
        -0.427506877216495f *
        (Y * (coeffs[0] + 0.856492345150334f * coeffs[1] + 0.554995960637719f * coeffs[2]) -
         0.988237752433297f * target_white);
    return numerator / denominator;
}
inline float clipChromaWhite(const std::array<float, 3>& coeffs, float target_white, float Y, float cos_h,
                             float sin_h) {
    const float eps = 1e-3f;
    const float max_Y = CIE_Y_1931_to_CIE_Y_2006(target_white);
    const float delta_Y = (max_Y - Y > 0.f) ? max_Y - Y : 0.f;  // MAX(max_Y - Y, 0.f)
    float max_chroma;
    if (delta_Y < eps)
        max_chroma = delta_Y / (eps * max_Y) * clipChromaWhiteRaw(coeffs, target_white, (1.f - eps) * max_Y, cos_h, sin_h);
    else
        max_chroma = clipChromaWhiteRaw(coeffs, target_white, Y, cos_h, sin_h);
    return max_chroma >= 0.f ? max_chroma : FLT_MAX;
}
inline float clipChromaBlack(const std::array<float, 3>& coeffs, float cos_h, float sin_h) {
    const float denominator = coeffs[0] * (0.979381443298969f * cos_h + 0.391752577319588f * sin_h) +
                              coeffs[1] * (0.0206185567010309f * cos_h + 0.608247422680412f * sin_h) -
                              coeffs[2] * (cos_h + sin_h);
    if (denominator == 0.f) return FLT_MAX;
    const float numerator =
        -0.427506877216495f * (coeffs[0] + 0.856492345150334f * coeffs[1] + 0.554995960637719f * coeffs[2]);
    const float max_chroma = numerator / denominator;
    return max_chroma >= 0.f ? max_chroma : FLT_MAX;
}
// Ych_max_chroma (MIN of glib: a < b ? a : b)
inline float ychMaxChroma(const M3& lmsToRgb, float target_white, float Y, float cos_h, float sin_h) {
    const auto mn = [](float a, float b) { return a < b ? a : b; };
    const float w = mn(mn(clipChromaWhite(lmsToRgb[0], target_white, Y, cos_h, sin_h),
                          clipChromaWhite(lmsToRgb[1], target_white, Y, cos_h, sin_h)),
                       clipChromaWhite(lmsToRgb[2], target_white, Y, cos_h, sin_h));
    const float b = mn(mn(clipChromaBlack(lmsToRgb[0], cos_h, sin_h), clipChromaBlack(lmsToRgb[1], cos_h, sin_h)),
                       clipChromaBlack(lmsToRgb[2], cos_h, sin_h));
    return mn(b, w);
}

// filmicrgb.c filmic_desaturate_v4 (glib MAX: a NaN ratio gives 0)
inline void desaturateV4(const Ych& original, Ych& final_, float saturation) {
    const float chroma_original = original.c * original.Y;
    float chroma_final = final_.c * final_.Y;
    const float delta_chroma = saturation * (chroma_original - chroma_final);
    const bool filmic_brightens = final_.Y > original.Y;
    const bool filmic_resat = chroma_original < chroma_final;
    const bool filmic_desat = chroma_original > chroma_final;
    const bool user_resat = saturation > 0.f;
    const bool user_desat = saturation < 0.f;
    chroma_final = (filmic_brightens && filmic_resat) ? (chroma_original + chroma_final) / 2.f
                   : ((user_resat && filmic_desat) || user_desat) ? chroma_final + delta_chroma
                                                                  : chroma_final;
    const float ratio = chroma_final / final_.Y;
    final_.c = ratio > 0.f ? ratio : 0.f;
}

// filmicrgb.c gamut_check_RGB against the output profile `m`; returns output RGB in [0, display_white]
inline std::array<float, 3> gamutCheckRgb(const RgbLms& m, float display_black, float display_white, const Ych& in) {
    const auto mn = [](float a, float b) { return a < b ? a : b; };
    const auto mx = [](float a, float b) { return a > b ? a : b; };
    const auto clamp = [](float x, float lo, float hi) { return x > hi ? hi : (x < lo ? lo : x); };
    std::array<float, 3> bright = ychToRgb(in, m.lmsToRgb);
    const float min_pix = mn(mn(bright[0], bright[1]), bright[2]);
    const float black_offset = mx(-min_pix, 0.f);
    for (float& v : bright) v += black_offset;
    const Ych brightened = rgbToYch(bright, m.rgbToLms);
    const float Y = clamp((in.Y + brightened.Y) / 2.f, CIE_Y_1931_to_CIE_Y_2006(display_black),
                          CIE_Y_1931_to_CIE_Y_2006(display_white));
    const float new_chroma = mn(in.c, ychMaxChroma(m.lmsToRgb, display_white, Y, in.cosH, in.sinH));
    std::array<float, 3> out = ychToRgb({Y, new_chroma, in.cosH, in.sinH}, m.lmsToRgb);
    for (float& v : out) v = clamp(v, 0.f, display_white);
    return out;
}

}  // namespace tonemap::tonemappers::gamut
