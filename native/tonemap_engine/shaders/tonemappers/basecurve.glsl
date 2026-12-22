// darktable "base curve" as the Custom curve tonemap, per pixel. GPU twin of
// tonemap::tonemappers::basecurve::render() (include/tonemap/tonemappers/BaseCurve.h, darktable 2dfd6bb7
// src/iop/basecurve.c apply_curve / apply_legacy_curve). The host compiles the curve (basecurve::compile: node
// tangents by monotone_hermite_set, extrapolation fit) and packs it with basecurve::packGpu.
// Scene-linear Rec.2020 in, display-linear Rec.2020 out.
//
// Below 1 the spline is evaluated directly (catmull_rom_val with the monotone tangents, flat before the first and
// after the last node), as the C++ reference does (darktable samples it into a 16-bit table). At and above 1:
// dt_iop_eval_exp with the fitted coefficients, capped at 1e30 so a steep fitted power law stays finite on the
// GPU (darktable returns inf there).
//
// The functions read the parameters in place: include once for the struct, declare the buffer, define
// RAWR_BASECURVE as its member (for example `#define RAWR_BASECURVE prm.baseCurve`) and include again for the
// functions. Passing the struct by value would copy the node array into a runtime-indexed local array, which
// Adreno miscompiles.
#ifndef RAWR_BASECURVE_STRUCT_GLSL
#define RAWR_BASECURVE_STRUCT_GLSL

struct RawrBaseCurve {
    vec4 header;     // node count, preserve (0 none .. 6 power), first x, last x
    vec4 ends;       // first y, last y
    vec4 unbounded;  // dt_iop_eval_exp coefficients
    vec4 luma;       // work profile luminance row (dt_rgb_norm LUMINANCE)
    vec4 nodes[20];  // x, y, tangent
};

#endif

#if defined(RAWR_BASECURVE) && !defined(RAWR_BASECURVE_GLSL)
#define RAWR_BASECURVE_GLSL

// The curve below 1 (CurveDataSample's three cases).
float rawrBaseCurveSpline(float v) {
    if (v < RAWR_BASECURVE.header.z) return RAWR_BASECURVE.ends.x;
    if (v > RAWR_BASECURVE.header.w) return RAWR_BASECURVE.ends.y;
    int n = int(RAWR_BASECURVE.header.x);
    int ival = n - 2;
    for (int i = 0; i < n - 2; i++) {
        if (v < RAWR_BASECURVE.nodes[i + 1].x) {
            ival = i;
            break;
        }
    }
    vec4 a = RAWR_BASECURVE.nodes[ival];
    vec4 b = RAWR_BASECURVE.nodes[ival + 1];
    float h = b.x - a.x;
    float dx = (v - a.x) / h;
    float dx2 = dx * dx;
    float dx3 = dx * dx2;
    float h00 = 2.0 * dx3 - 3.0 * dx2 + 1.0;
    float h10 = dx3 - 2.0 * dx2 + dx;
    float h01 = -2.0 * dx3 + 3.0 * dx2;
    float h11 = dx3 - dx2;
    return h00 * a.y + h10 * h * a.z + h01 * b.y + h11 * h * b.z;
}

// spline below 1, dt_iop_eval_exp at and above
float rawrBaseCurveValue(float v) {
    return v < 1.0 ? rawrBaseCurveSpline(v)
                   : min(RAWR_BASECURVE.unbounded.y * pow(v * RAWR_BASECURVE.unbounded.x, RAWR_BASECURVE.unbounded.z),
                         1e30);
}

// dt_rgb_norm (preserve 1..6)
float rawrBaseCurveNorm(vec3 c, int preserve) {
    if (preserve == 1) return dot(RAWR_BASECURVE.luma.xyz, c);
    if (preserve == 2) return max(max(c.r, c.g), c.b);
    if (preserve == 4) return c.r + c.g + c.b;
    if (preserve == 5) return length(c);
    if (preserve == 6) {
        vec3 sq = c * c;
        float sum = sq.r + sq.g + sq.b;
        return sum != 0.0 ? dot(c, sq) / sum : 0.0;
    }
    return (c.r + c.g + c.b) * 0.3333333433;  // average (mean3f)
}

vec3 rawrBaseCurveRender(vec3 c) {
    int preserve = int(RAWR_BASECURVE.header.y);
    if (preserve == 0)  // apply_legacy_curve
        return max(vec3(rawrBaseCurveValue(c.r), rawrBaseCurveValue(c.g), rawrBaseCurveValue(c.b)), vec3(0.0));
    // apply_curve
    float lum = rawrBaseCurveNorm(c, preserve);
    float ratio = 1.0;
    if (lum > 0.0) ratio = rawrBaseCurveValue(lum) / lum;
    return max(ratio * c, vec3(0.0));
}

#endif
