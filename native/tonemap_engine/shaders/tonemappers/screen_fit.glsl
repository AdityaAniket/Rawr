// Screen fit after a tonemap: darktable filmic rgb's gamut mapping with the pixel as both "original" and
// "final" colour (display black 0). GPU twin of tonemap::tonemappers::screenfit::fit (ScreenFit.h, which
// documents the source). Display-linear Rec.2020 in, linear output RGB in [0, display white] out.
// Needs gamut_mapping.glsl.
#ifndef RAWR_SCREEN_FIT_GLSL
#define RAWR_SCREEN_FIT_GLSL

struct RawrScreenFit {
    mat4 workToLms;  // upper-left 3x3
    mat4 lmsToOut;
    mat4 outToLms;
    vec4 config;  // display white, unused x3
};

vec3 rawrScreenFit(RawrScreenFit f, vec3 rec2020) {
    vec4 ych = rawrLmsToYch(mat3(f.workToLms) * rec2020);
    vec4 original = ych;
    float white = f.config.x;
    ych.x = clamp(ych.x, 0.0, rawrCieY1931To2006(white));
    ych = rawrDesaturateV4(original, ych);
    ych = rawrGamutCheckYrg(ych);
    return rawrGamutCheckRgb(mat3(f.lmsToOut), mat3(f.outToLms), 0.0, white, ych);
}

#endif
