// "Profile curve" tonemap (DNG SDK render), per pixel. GPU twin of tonemap::tonemappers::profilecurve::render()
// (include/tonemap/tonemappers/ProfileCurve.h). The host compiles the tables (profilecurve::compile: exposure
// ramp, exposure tone + DCP tone curve or ACR3, 4096 + 1 entries each) and packs them with profilecurve::packGpu.
// Scene-linear Rec.2020 in, display-linear Rec.2020 out.
//
// The functions read the tables in place: include once for the struct, declare an std430 buffer holding it,
// define RAWR_PROFILECURVE as its member (for example `#define RAWR_PROFILECURVE prm.profileCurve`) and include
// again for the functions (no copy into a runtime-indexed local array, which Adreno miscompiles).
#ifndef RAWR_PROFILECURVE_STRUCT_GLSL
#define RAWR_PROFILECURVE_STRUCT_GLSL

struct RawrProfileCurve {
    mat4 toProPhoto;   // Rec.2020 (input scale folded in) -> linear ProPhoto, upper-left 3x3
    mat4 toFinal;      // linear ProPhoto -> Rec.2020
    float ramp[4098];  // exposure ramp (dng_1d_table, guard entry last)
    float tone[4098];  // exposure tone + tone curve
};

#endif

#if defined(RAWR_PROFILECURVE) && !defined(RAWR_PROFILECURVE_GLSL)
#define RAWR_PROFILECURVE_GLSL

// dng_1d_table::Interpolate (x in [0, 1])
float rawrProfileRamp(float x) {
    float y = x * 4096.0;
    int index = int(y);
    float fract = y - float(index);
    return RAWR_PROFILECURVE.ramp[index] * (1.0 - fract) + RAWR_PROFILECURVE.ramp[index + 1] * fract;
}
float rawrProfileTone(float x) {
    float y = x * 4096.0;
    int index = int(y);
    float fract = y - float(index);
    return RAWR_PROFILECURVE.tone[index] * (1.0 - fract) + RAWR_PROFILECURVE.tone[index + 1] * fract;
}

// RGBTone: curve on the largest and smallest value, the middle one interpolated. Returns (hi, mid, lo).
vec3 rawrProfileRgbTone(float hi, float mid, float lo) {
    float h = rawrProfileTone(hi);
    float l = rawrProfileTone(lo);
    return vec3(h, l + ((h - l) * (mid - lo) / (hi - lo)), l);
}

vec3 rawrProfileCurveRender(vec3 c) {
    // RefBaselineABCtoRGB (no camera clip), then the exposure ramp per channel
    vec3 p = clamp(mat3(RAWR_PROFILECURVE.toProPhoto) * c, 0.0, 1.0);
    float r = rawrProfileRamp(p.r), g = rawrProfileRamp(p.g), b = rawrProfileRamp(p.b);
    // RefBaselineRGBTone, its seven cases with fixed swizzles
    vec3 o;
    if (r >= g) {
        if (g > b) {
            o = rawrProfileRgbTone(r, g, b);
        } else if (b > r) {
            vec3 t = rawrProfileRgbTone(b, r, g);
            o = vec3(t.y, t.z, t.x);
        } else if (b > g) {
            vec3 t = rawrProfileRgbTone(r, b, g);
            o = vec3(t.x, t.z, t.y);
        } else {
            float rr = rawrProfileTone(r), gg = rawrProfileTone(g);
            o = vec3(rr, gg, gg);
        }
    } else {
        if (r >= b) {
            vec3 t = rawrProfileRgbTone(g, r, b);
            o = vec3(t.y, t.x, t.z);
        } else if (b > g) {
            vec3 t = rawrProfileRgbTone(b, g, r);
            o = vec3(t.z, t.y, t.x);
        } else {
            vec3 t = rawrProfileRgbTone(g, b, r);
            o = vec3(t.z, t.x, t.y);
        }
    }
    // RefBaselineRGBtoRGB
    return clamp(mat3(RAWR_PROFILECURVE.toFinal) * o, 0.0, 1.0);
}

#endif
