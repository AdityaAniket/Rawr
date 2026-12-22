// HDR render of the Custom curve and Profile curve tonemaps (ours; no reference, see tonemap/look/LookTonemap.h
// kHdrCurveKnee): the display-linear Rec.2020 colour is scaled by g(Y) = 1 + (headroom - 1) * smoothstep(knee, 1, Y),
// Y its Rec.2020 luminance. The knee is fit.config.y (0 = no stretch, Sigmoid and filmic rgb), the headroom
// fit.config.z. GPU twin of the stretch in tonemap::look::tonemapperOutput. Needs screen_fit.glsl.
#ifndef RAWR_HDR_STRETCH_GLSL
#define RAWR_HDR_STRETCH_GLSL

vec3 rawrHdrStretch(RawrScreenFit f, vec3 display) {
    float knee = f.config.y;
    if (knee <= 0.0) return display;
    float y = dot(vec3(0.2627, 0.6780, 0.0593), display);
    float t = clamp((y - knee) / (1.0 - knee), 0.0, 1.0);
    t = t * t * (3.0 - 2.0 * t);
    return display * (1.0 + (f.config.z - 1.0) * t);
}

#endif
