#ifndef RAWR_DHZ_APPLY_GLSL
#define RAWR_DHZ_APPLY_GLSL
// Dehaze recovery at full size (Dehaze.h): Fast Guided Filter upsample (He & Sun 2015) of the small copy's
// box-averaged guided-filter coefficients, haze = a . I + b, t = max(1 - strength haze, t_min),
// out = (I - A) / t + A (darktable hazeremoval.c). The includer defines `vec4 dhzCoef(uint i)`.
struct DhzState {
    uint prefix, rank, total, pad;  // exact quantile search (radix select)
    float crit, critB, distanceMax, tmin;
    vec4 A;                         // airlight, small-copy scale
};

// out = (I - A) / t + A in the stored scale, for a known transmission t.
vec3 dhzRecoverWith(vec3 I, float t, float invExposure, vec3 A) {
    vec3 a = A / invExposure;
    return (I - a) * (1.0 / t) + a;
}

// A second image of the same scene that differs from the first by a per-pixel scale (the highlight-compressed SDR
// copy): it takes the first's ratio O / I, which is its own recovery where the two agree. The first's airlight
// offset applied to compressed highlights would drive them negative (black).
vec3 dhzRecoverCompanion(vec3 I2, vec3 I, vec3 O) { return mix(I2, I2 * (O / I), greaterThan(abs(I), vec3(1e-6))); }

// I: full-size pixel as stored; small: small-copy size; invExposure: stored -> estimate scale.
vec3 dhzRecover(vec3 I, ivec2 q, uvec2 full, uvec2 small, float strength, float invExposure, vec3 A, float tmin,
                out float t) {
    vec2 f = clamp((vec2(q) + 0.5) * (vec2(small) / vec2(full)) - 0.5, vec2(0.0), vec2(small) - 1.0);
    ivec2 p0 = min(ivec2(f), ivec2(small) - 1), p1 = min(p0 + 1, ivec2(small) - 1);
    vec2 w = f - vec2(p0);
    vec4 c = (1.0 - w.y) * ((1.0 - w.x) * dhzCoef(uint(p0.y) * small.x + uint(p0.x)) +
                            w.x * dhzCoef(uint(p0.y) * small.x + uint(p1.x))) +
             w.y * ((1.0 - w.x) * dhzCoef(uint(p1.y) * small.x + uint(p0.x)) +
                    w.x * dhzCoef(uint(p1.y) * small.x + uint(p1.x)));
    float haze = dot(c.rgb, I * invExposure) + c.a;
    t = max(1.0 - strength * haze, tmin);
    return dhzRecoverWith(I, t, invExposure, A);
}
#endif
