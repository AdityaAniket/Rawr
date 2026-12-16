// Shared by the chroma denoise passes. Variance-stabilised (VST) domain: every channel's noise var(z) = a'*z + b' becomes unit variance
// through v = 2*sqrt(a'*z + b') / a'; the colour axes are orthonormal, so white noise stays unit variance in Y, U and V.
// The green-channel noise model (a, b) is not a push constant: the GPU measures it from the image in the same submission (chroma_fit.comp,
// chroma_level.comp) and every pass that transforms reads it from the LensShading header (noiseModel).
layout(push_constant) uniform Parameters {
    vec4 wb;    // white balance gains (green = 1)
    uvec4 dim;  // full width, full height, half width, half height
    uvec4 ctl;  // scale, last, strip: half-resolution row of plane row 0, final pass rows (plane-local half rows lo | hi << 16)
    // dim.zw is the size of the half-resolution planes of the current strip (whole image when one strip)
    vec4 prm;   // k (threshold multiplier), kc (chroma edge stop), kg (luma guide edge stop), ku (upsample guide)
    vec4 mrg;   // x: input is a multiframe merge (band noise shape differs, no black-clip bias); y: luma reference threshold (VST units); z: unused; w: real-colour protection threshold (|pixel chroma - smooth chroma|^2 in noise units^2, 0 = off)
    vec4 lum;   // unused, threshold multiplier for chroma bands 3-6 (>= 100: discarded), luma fine band Wiener threshold, clip-bias correction on (1) / off (0)
}
p;

// ---- lens shading -------------------------------------------------------------------------------------------------------------------------
// The input carries lens-shading gains (applied after capture, before this denoise): a pixel with gain g has g times the sensor's signal and
// g^2 times its read noise. The noise model holds for the sensor values, so every stage works on x / g (per channel) and multiplies g back
// after the inverse transform. The gain is taken per half-resolution pixel (at its 2x2 block centre): it changes by well under 1% across two
// pixels. Passes that need it define CHROMA_LSC_BINDING (storage buffer: header, then Camera2's [R, G_even, G_odd, B] grid). The header also
// holds the noise model, so those passes (the ones that apply the VST) read both from it.
#ifdef CHROMA_LSC_BINDING
layout(std430, set = 0, binding = CHROMA_LSC_BINDING) readonly buffer LensShading {
    uvec4 lscGrid;    // grid width, grid height, sensor width, sensor height (0 width: no shading)
    uvec4 lscCrop;    // image origin on the sensor (x, y), sensor pixels per image pixel, unused
    vec4 noiseModel;  // green-channel model of the sensor values (variance = x * level + y), merged level multiplier (already applied), measured (1) / supplied (0)
    vec4 lscGains[];
};
vec2 noiseAB() { return noiseModel.xy; }
bool shadingOn() { return lscGrid.x >= 2u && lscGrid.y >= 2u; }
vec2 shadingGridPos(ivec2 hpGlobal) {  // grid coordinates of a half-resolution pixel's 2x2 block centre
    vec2 sensorPos = vec2(lscCrop.xy) + (vec2(hpGlobal) * 2.0 + 0.5) * float(lscCrop.z);
    vec2 uv = clamp(sensorPos / max(vec2(lscGrid.zw) - 1.0, vec2(1.0)), vec2(0.0), vec2(1.0));
    return uv * vec2(lscGrid.xy - 1u);
}
vec3 shadingHalf(ivec2 hpGlobal) {  // gain of the half-resolution pixel at global half-resolution coordinates (R, mean of the greens, B)
    if (lscGrid.x < 2u || lscGrid.y < 2u) return vec3(1.0);
    vec2 gp = shadingGridPos(hpGlobal);
    uvec2 p0 = uvec2(floor(gp)), p1 = min(p0 + 1u, lscGrid.xy - 1u);
    vec2 f = fract(gp);
    vec4 g = mix(mix(lscGains[p0.y * lscGrid.x + p0.x], lscGains[p0.y * lscGrid.x + p1.x], f.x),
                 mix(lscGains[p1.y * lscGrid.x + p0.x], lscGains[p1.y * lscGrid.x + p1.x], f.x), f.y);
    return max(vec3(g.r, 0.5 * (g.g + g.b), g.a), vec3(1e-3));
}
#else
bool shadingOn() { return false; }
vec3 shadingHalf(ivec2 hpGlobal) { return vec3(1.0); }
vec2 noiseAB() { return vec2(1.0, 0.0); }  // passes without the header do not transform
#endif

const float kInvSqrt2 = 0.70710678118654752;
const float kInvSqrt3 = 0.57735026918962576;
const float kInvSqrt6 = 0.40824829046386302;

// per-channel model of the white-balanced values: a' = a * wb, b' = b * wb^2
vec3 noiseAp() { return noiseAB().x * p.wb.rgb; }
vec3 noiseBp() { return noiseAB().y * p.wb.rgb * p.wb.rgb; }
vec3 vstForward(vec3 x) {
    vec3 z = x * p.wb.rgb, ap = noiseAp();
    return 2.0 * sqrt(max(z / ap + noiseBp() / (ap * ap), vec3(0.0)));
}
vec3 vstInverse(vec3 v) {
    vec3 ap = noiseAp();
    vec3 z = ap * v * v * 0.25 - noiseBp() / ap;
    return z / p.wb.rgb;
}
// (U, V, Y)
vec3 toAxes(vec3 v) {
    return vec3((v.r - v.b) * kInvSqrt2, (2.0 * v.g - v.r - v.b) * kInvSqrt6, (v.r + v.g + v.b) * kInvSqrt3);
}
vec3 fromAxes(vec3 a) {
    float y = a.z * kInvSqrt3;
    return vec3(y + a.x * kInvSqrt2 - a.y * kInvSqrt6, y + 2.0 * a.y * kInvSqrt6, y - a.x * kInvSqrt2 - a.y * kInvSqrt6);
}

// Band noise std of the half-resolution chroma in VST units (measured across ten bursts of four phone families, spread 3-7%).
const float kSigU[6] = float[6](0.294, 0.149, 0.075, 0.038, 0.020, 0.011);
const float kSigV[6] = float[6](0.247, 0.120, 0.059, 0.030, 0.016, 0.008);
const float kLowU = 0.017, kLowV = 0.010;
// Merged input (Rexture, measured on six bursts of four phone families): the merge cleans fine bands to ~0.36x of a single frame but coarse bands only
// to 0.5-0.6x, so relative to the fine bands the coarse band noise is larger. Multipliers on the tables above (noise level normalised to the fine bands).
const float kMrgU[6] = float[6](0.97, 0.94, 1.00, 1.19, 1.44, 1.67);
const float kMrgV[6] = float[6](1.00, 0.97, 1.00, 1.08, 1.22, 1.39);
// Same for the luma axis Y' (unit-variance noise per pixel; measured across eleven bursts of four phone families, spread about 5%).
const float kSigY[6] = float[6](0.62, 0.153, 0.068, 0.034, 0.019, 0.012);
const float kFineU = 0.23, kFineV = 0.22;  // full resolution chroma fine band (pixel minus bilinear of its 2x2 mean), single frame
const float kMrgFine = 1.10;               // merged input, same normalisation as kMrg*
const float kFineY = 0.96;  // full resolution fine band: pixel minus the bilinear upsample of its 2x2 mean

float levelVariance(int s) {  // chroma noise variance of the image entering scale s (averaged over U and V)
    float u = kLowU * kLowU, v = kLowV * kLowV;
    for (int j = s; j < 6; j++) { u += kSigU[j] * kSigU[j]; v += kSigV[j] * kSigV[j]; }
    return 0.5 * (u + v);
}

// ---- black-clip bias -------------------------------------------------------------------------------------------------------------------
// Where the signal is below the noise, samples clipped at black no longer average to the true level (E[max(x,0)] > mean). The channel means
// are solved back from the clipped smooth level with the known noise model; used only where the input really contains clipped samples.
float erfApprox(float x) {  // Abramowitz-Stegun 7.1.26
    float t = 1.0 / (1.0 + 0.3275911 * abs(x));
    float y = 1.0 - (((((1.061405429 * t - 1.453152027) * t) + 1.421413741) * t - 0.284496736) * t + 0.254829592) * t * exp(-x * x);
    return x < 0.0 ? -y : y;
}
float clippedMean(float mu, float a, float b) {
    float sg = sqrt(max(a * max(mu, 0.0) + b, 1e-12));
    float z = mu / sg;
    return mu * 0.5 * (1.0 + erfApprox(z * kInvSqrt2)) + sg * 0.3989422804 * exp(-0.5 * z * z);
}
// Per-sample fraction of values clipped at black (smoothed) over which chroma fades to neutral: with that much clipping the colour is not observable.
const float kClipFadeLo = 0.15, kClipFadeHi = 0.30;

bool clipBiasOn() { return p.lum.w > 0.5 && p.mrg.x < 0.5; }  // black-clip bias correction: single frames only

float clipBiasDelta(float m, float a, float b) {  // returns mu - m
    float mu = m;
    for (int i = 0; i < 10; i++) {
        float sg = sqrt(max(a * max(mu, 0.0) + b, 1e-12));
        float phi = 0.5 * (1.0 + erfApprox(mu / sg * kInvSqrt2));
        mu = max(mu + (m - clippedMean(mu, a, b)) / max(phi, 0.15), 0.0);  // radiance is never negative
    }
    return mu - m;
}
