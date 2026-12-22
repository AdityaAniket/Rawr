// darktable "filmic rgb" (colour science v7, spline v3), per pixel. GPU twin of
// tonemap::tonemappers::filmic::render() (include/tonemap/tonemappers/FilmicRgb.h, darktable 2dfd6bb7
// src/iop/filmicrgb.c filmic_v5); the host compiles the parameters (filmic::compile) and packs them with
// filmic::packGpu. Scene-linear Rec.2020 in, display-linear Rec.2020 out, fitted into the output gamut.
// Needs gamut_mapping.glsl.
#ifndef RAWR_FILMIC_GLSL
#define RAWR_FILMIC_GLSL

struct RawrFilmic {
    vec4 log;         // grey source, black source (EV), dynamic range (EV), output power
    vec4 display;     // display black, display white, norm min, norm max
    vec4 toe;         // spline M1..M4, toe segment
    vec4 shoulder;    // spline M1..M4, shoulder segment
    vec4 extra;       // toe M5, shoulder M5, latitude M1 (offset), latitude M2 (slope)
    vec4 latitude;    // latitude min, latitude max, saturation, unused
    uvec4 type;       // toe curve, shoulder curve (0 hard, 1 soft, 2 safe)
    mat4 workToLms;   // upper-left mat3s
    mat4 lmsToWork;
    mat4 outputToLms;
    mat4 lmsToOutput;
};

// filmic_spline
float rawrFilmicSpline(RawrFilmic f, float x) {
    if (x < f.latitude.x) {
        vec4 m = f.toe;
        if (f.type.x == 0u) return m.x + x * (m.y + x * (m.z + x * (m.w + x * f.extra.x)));
        if (f.type.x == 1u) return m.x + x * (m.y + x * (m.z + x * m.w));
        float xi = f.latitude.x - x;
        float rat = xi * (xi * m.y + 1.0);
        return m.w - m.x * rat / (rat + m.z);
    }
    if (x > f.latitude.y) {
        vec4 m = f.shoulder;
        if (f.type.y == 0u) return m.x + x * (m.y + x * (m.z + x * (m.w + x * f.extra.y)));
        if (f.type.y == 1u) return m.x + x * (m.y + x * (m.z + x * m.w));
        float xi = x - f.latitude.y;
        float rat = xi * (xi * m.y + 1.0);
        return m.w + m.x * rat / (rat + m.z);
    }
    return f.extra.z + x * f.extra.w;
}

// log_tonemapping_v2. darktable clips NaN / -inf logs (x <= 0) to 0 with glib MAX; GPU min/max of NaN is
// undefined, so the argument is floored at the smallest normal float, whose log is already below any black.
float rawrFilmicLog(RawrFilmic f, float x) {
    return clamp((log2(max(x / f.log.x, 1.175494351e-38)) - f.log.y) / f.log.z, 0.0, 1.0);
}

float rawrFilmicCurve(RawrFilmic f, float x) {
    return pow(clamp(rawrFilmicSpline(f, rawrFilmicLog(f, x)), f.display.x, f.display.y), f.log.w);
}

// Linear output RGB (the output profile filmic was packed for), inside [0, display white].
vec3 rawrFilmicRenderOut(RawrFilmic f, vec3 rgb) {
    // RGB_tone_mapping_v4
    vec3 naive = vec3(rawrFilmicSpline(f, rawrFilmicLog(f, rgb.r)), rawrFilmicSpline(f, rawrFilmicLog(f, rgb.g)),
                      rawrFilmicSpline(f, rawrFilmicLog(f, rgb.b)));
    naive = pow(clamp(naive, 0.0, f.display.y), vec3(f.log.w));
    // norm_tone_mapping_v4, max RGB
    float norm = clamp(max(max(rgb.r, rgb.g), rgb.b), f.display.z, f.display.w);
    vec3 ratios = rgb / norm;
    norm = rawrFilmicCurve(f, norm);
    float sat = f.latitude.z;
    vec3 mixed = (0.5 - sat) * naive + (0.5 + sat) * (ratios * norm);

    vec4 original = rawrLmsToYch(mat3(f.workToLms) * rgb);
    vec4 final_ = rawrLmsToYch(mat3(f.workToLms) * mixed);
    final_.y = min(original.y, final_.y);

    // gamut_mapping: hue of the input, luminance into the display range
    final_.zw = original.zw;
    float yBlack = rawrCieY1931To2006(f.display.x), yWhite = rawrCieY1931To2006(f.display.y);
    final_.x = clamp(final_.x, yBlack, yWhite);
    final_ = rawrDesaturateV4(original, final_);  // saturation 0
    final_ = rawrGamutCheckYrg(final_);
    return rawrGamutCheckRgb(mat3(f.lmsToOutput), mat3(f.outputToLms), f.display.x, f.display.y, final_);
}

vec3 rawrFilmicRender(RawrFilmic f, vec3 rgb) {
    return mat3(f.lmsToWork) * (mat3(f.outputToLms) * rawrFilmicRenderOut(f, rgb));
}

#endif
