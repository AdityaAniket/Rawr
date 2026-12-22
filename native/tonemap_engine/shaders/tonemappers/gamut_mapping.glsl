// darktable constant-hue gamut mapping in Kirk / Filmlight Yrg, per pixel. GPU twin of
// include/tonemap/tonemappers/GamutMapping.h (darktable 2dfd6bb7 src/common/gamut_mapping.h and the Yrg
// conversions of src/common/colorspaces_inline_conversions.h). Ych = vec4(Y, c, cos h, sin h).
#ifndef RAWR_GAMUT_MAPPING_GLSL
#define RAWR_GAMUT_MAPPING_GLSL

const float RAWR_FLT_MAX = 3.402823466e38;
const vec2 RAWR_YRG_WHITE = vec2(0.21902143, 0.54371398);  // D65 r, g

float rawrCieY1931To2006(float x) { return 1.05785528 * x; }

// filmlightRGB_D65_to_LMS_D65 / LMS_D65_to_filmlightRGB_D65 (columns = rows of GamutMapping.h)
const mat3 RAWR_GRADING_TO_LMS = mat3(0.95, 0.05, 0.00, 0.38, 0.62, 0.00, 0.00, 0.03, 0.97);
const mat3 RAWR_LMS_TO_GRADING = mat3(1.08771930, -0.0877193, 0.0, -0.66666667, 1.66666667, 0.0,
                                      0.02061856, -0.05154639, 1.03092784);

vec4 rawrLmsToYch(vec3 LMS) {
    float Y = 0.68990272 * LMS.x + 0.34832189 * LMS.y;
    float a = LMS.x + LMS.y + LMS.z;
    vec3 lms = a == 0.0 ? vec3(0.0) : LMS / a;
    vec3 rgb = RAWR_LMS_TO_GRADING * lms;
    float r = rgb.x - RAWR_YRG_WHITE.x;
    float g = rgb.y - RAWR_YRG_WHITE.y;
    float c = sqrt(g * g + r * r);
    return vec4(Y, c, c != 0.0 ? r / c : 1.0, c != 0.0 ? g / c : 0.0);
}
vec3 rawrYchToLms(vec4 ych) {
    float r = ych.y * ych.z + RAWR_YRG_WHITE.x;
    float g = ych.y * ych.w + RAWR_YRG_WHITE.y;
    vec3 lms = RAWR_GRADING_TO_LMS * vec3(r, g, 1.0 - r - g);
    float denom = 0.68990272 * lms.x + 0.34832189 * lms.y;
    float a = denom == 0.0 ? 0.0 : ych.x / denom;
    return lms * a;
}

// gamut_check_Yrg: clip chroma at constant hue and luminance to the Yrg / LMS triangle
vec4 rawrGamutCheckYrg(vec4 ych) {
    float r = ych.y * ych.z + RAWR_YRG_WHITE.x;
    float g = ych.y * ych.w + RAWR_YRG_WHITE.y;
    float maxC = ych.y;
    if (r < 0.0) maxC = min(-RAWR_YRG_WHITE.x / ych.z, maxC);
    if (g < 0.0) maxC = min(-RAWR_YRG_WHITE.y / ych.w, maxC);
    if (r + g > 1.0) maxC = min((1.0 - RAWR_YRG_WHITE.x - RAWR_YRG_WHITE.y) / (ych.z + ych.w), maxC);
    return vec4(ych.x, maxC, ych.zw);
}

float rawrClipChromaWhiteRaw(vec3 coeffs, float targetWhite, float Y, float cosH, float sinH) {
    float denYCoeff = coeffs.x * (0.979381443298969 * cosH + 0.391752577319588 * sinH) +
                      coeffs.y * (0.0206185567010309 * cosH + 0.608247422680412 * sinH) - coeffs.z * (cosH + sinH);
    float denTarget = targetWhite * (0.68285981628866 * cosH + 0.482137060515464 * sinH);
    if (denYCoeff == 0.0) return RAWR_FLT_MAX;
    if (Y <= denTarget / denYCoeff) return RAWR_FLT_MAX;
    float den = Y * denYCoeff - denTarget;
    float num = -0.427506877216495 *
                (Y * (coeffs.x + 0.856492345150334 * coeffs.y + 0.554995960637719 * coeffs.z) -
                 0.988237752433297 * targetWhite);
    return num / den;
}
float rawrClipChromaWhite(vec3 coeffs, float targetWhite, float Y, float cosH, float sinH) {
    const float eps = 1e-3;
    float maxY = rawrCieY1931To2006(targetWhite);
    float deltaY = maxY - Y > 0.0 ? maxY - Y : 0.0;
    float maxChroma;
    if (deltaY < eps) {
        // darktable: delta_Y / (eps * max_Y) * raw; raw may be FLT_MAX, so keep the product finite
        float raw = rawrClipChromaWhiteRaw(coeffs, targetWhite, (1.0 - eps) * maxY, cosH, sinH);
        maxChroma = raw >= RAWR_FLT_MAX ? (deltaY > 0.0 ? RAWR_FLT_MAX : 0.0) : deltaY / (eps * maxY) * raw;
    } else {
        maxChroma = rawrClipChromaWhiteRaw(coeffs, targetWhite, Y, cosH, sinH);
    }
    return maxChroma >= 0.0 ? maxChroma : RAWR_FLT_MAX;
}
float rawrClipChromaBlack(vec3 coeffs, float cosH, float sinH) {
    float den = coeffs.x * (0.979381443298969 * cosH + 0.391752577319588 * sinH) +
                coeffs.y * (0.0206185567010309 * cosH + 0.608247422680412 * sinH) - coeffs.z * (cosH + sinH);
    if (den == 0.0) return RAWR_FLT_MAX;
    float maxChroma = -0.427506877216495 * (coeffs.x + 0.856492345150334 * coeffs.y + 0.554995960637719 * coeffs.z) / den;
    return maxChroma >= 0.0 ? maxChroma : RAWR_FLT_MAX;
}
// Ych_max_chroma; lmsToRgb rows = the coefficients giving R, G, B from LMS
float rawrYchMaxChroma(mat3 lmsToRgb, float targetWhite, float Y, float cosH, float sinH) {
    mat3 rows = transpose(lmsToRgb);
    float w = min(min(rawrClipChromaWhite(rows[0], targetWhite, Y, cosH, sinH),
                      rawrClipChromaWhite(rows[1], targetWhite, Y, cosH, sinH)),
                  rawrClipChromaWhite(rows[2], targetWhite, Y, cosH, sinH));
    float b = min(min(rawrClipChromaBlack(rows[0], cosH, sinH), rawrClipChromaBlack(rows[1], cosH, sinH)),
                  rawrClipChromaBlack(rows[2], cosH, sinH));
    return min(b, w);
}

// filmicrgb.c filmic_desaturate_v4 (zero-luminance guard: darktable's 0 / 0 -> MAX(NaN, 0) = 0)
vec4 rawrDesaturateV4(vec4 original, vec4 final_) {
    float chromaOriginal = original.y * original.x;
    float chromaFinal = final_.y * final_.x;
    if (final_.x > original.x && chromaOriginal < chromaFinal) chromaFinal = (chromaOriginal + chromaFinal) / 2.0;
    final_.y = final_.x > 0.0 ? max(chromaFinal / final_.x, 0.0) : 0.0;
    return final_;
}

// filmicrgb.c gamut_check_RGB in the output profile; returns output RGB in [0, display white]
vec3 rawrGamutCheckRgb(mat3 lmsToOut, mat3 outToLms, float displayBlack, float displayWhite, vec4 ych) {
    float yBlack = rawrCieY1931To2006(displayBlack), yWhite = rawrCieY1931To2006(displayWhite);
    vec3 bright = lmsToOut * rawrYchToLms(ych);
    // Inside the output gamut and not in the white-point ramp (the last 1e-3 of Y, where Ych_max_chroma scales the
    // chroma down) the steps below return the colour itself: nothing is brightened, the luminance is the colour's
    // own, and its chroma is within the gamut boundary Ych_max_chroma finds. Same result, none of that work.
    if (ych.x >= yBlack && ych.x <= yWhite - 1.1e-3 && min(min(bright.r, bright.g), bright.b) >= 0.0 &&
        max(max(bright.r, bright.g), bright.b) <= displayWhite)
        return bright;
    bright += vec3(max(-min(min(bright.r, bright.g), bright.b), 0.0));
    vec4 brightened = rawrLmsToYch(outToLms * bright);
    float Y = clamp((ych.x + brightened.x) / 2.0, yBlack, yWhite);
    float chroma = min(ych.y, rawrYchMaxChroma(lmsToOut, displayWhite, Y, ych.z, ych.w));
    return clamp(lmsToOut * rawrYchToLms(vec4(Y, chroma, ych.zw)), 0.0, displayWhite);
}

#endif
