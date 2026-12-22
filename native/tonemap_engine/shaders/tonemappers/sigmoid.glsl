// darktable "sigmoid" tone mapper, per pixel. GPU twin of tonemap::tonemappers::sigmoid::render()
// (include/tonemap/tonemappers/Sigmoid.h, darktable 2dfd6bb7 src/iop/sigmoid.c); the host compiles the parameters
// (sigmoid::compile) and packs them with sigmoid::packGpu. Scene-linear Rec.2020 in, display-linear Rec.2020 out.
//
// darktable's _pixel_channel_order + array indexing is spelled out as fixed swizzles per case: no runtime-indexed
// vectors (Adreno miscompiles them).
#ifndef RAWR_SIGMOID_GLSL
#define RAWR_SIGMOID_GLSL

struct RawrSigmoid {
    vec4 curve;            // white target, paper exposure, film fog, film power
    vec4 config;           // paper power, black target, hue preservation (0..1), method (0 per channel, 1 RGB ratio)
    mat4 baseToRendering;  // upper-left mat3
    mat4 renderingToBase;
};

const float RAWR_SIGMOID_ONE_THIRD = 0.3333333433;  // DT_ONE_THIRD 0x1.555556p-2f

// _generalized_loglogistic_sigmoid
float rawrSigmoidCurve(RawrSigmoid s, float value) {
    // darktable returns the magnitude when the film response overflows (inf / inf = NaN). NaN / inf tests are not
    // reliable in GPU fast-math builds (and x / y may run as x * (1 / y), whose reciprocal of a huge y flushes to
    // 0), so the response is capped at 1e30 instead: the ratio is then 1 in float (paper exposure << 1e30), the
    // same magnitude result. Below the cap the expression is darktable's.
    float filmResponse = min(pow(s.curve.z + max(value, 0.0), s.curve.w), 1e30);
    return s.curve.x * pow(filmResponse / (s.curve.y + filmResponse), s.config.x);
}

// _desaturate_negative_values
vec3 rawrSigmoidDesaturateNegative(vec3 v) {
    float average = max((v.r + v.g + v.b) * RAWR_SIGMOID_ONE_THIRD, 0.0);
    float minValue = min(min(v.r, v.g), v.b);
    float factor = minValue < 0.0 ? -average / (minValue - average) : 1.0;
    return vec3(average) + factor * (v - vec3(average));
}

// _pixel_channel_order as a case number; gather = (v[min], v[mid], v[max]), scatter = its inverse.
uint rawrSigmoidOrder(vec3 v) {
    if (v.r >= v.g) {
        if (v.g > v.b) return 0u;  // r >= g > b      min b, mid g, max r
        if (v.b > v.r) return 1u;  // b > r >= g      min g, mid r, max b
        if (v.b > v.g) return 2u;  // r >= b > g      min g, mid b, max r
        return 0u;                 // r == g == b
    }
    if (v.r >= v.b) return 3u;     // g > r >= b      min b, mid r, max g
    if (v.b > v.g) return 4u;      // b > g > r       min r, mid g, max b
    return 5u;                     // g >= b > r      min r, mid b, max g
}
vec3 rawrSigmoidGather(vec3 v, uint o) {
    if (o == 0u) return v.zyx;
    if (o == 1u) return v.yxz;
    if (o == 2u) return v.yzx;
    if (o == 3u) return v.zxy;
    if (o == 4u) return v.xyz;
    return v.xzy;
}
vec3 rawrSigmoidScatter(vec3 s, uint o) {
    if (o == 0u) return s.zyx;
    if (o == 1u) return s.yxz;
    if (o == 2u) return s.zxy;
    if (o == 3u) return s.yzx;
    if (o == 4u) return s.xyz;
    return s.xzy;
}

// _preserve_hue_and_energy on sorted (min, mid, max) triples
vec3 rawrSigmoidPreserveHue(vec3 i, vec3 p, float hue) {
    float chroma = i.z - i.x;
    float midscale = chroma != 0.0 ? (i.y - i.x) / chroma : 0.0;
    float fullHueCorrection = p.x + (p.z - p.x) * midscale;
    float naiveHueMid = (1.0 - hue) * p.y + hue * fullHueCorrection;
    float perChannelEnergy = p.x + p.y + p.z;
    float naiveHueEnergy = p.x + naiveHueMid + p.z;
    float minPlusMid = i.x + i.y;
    float blend = minPlusMid != 0.0 ? 2.0 * i.x / minPlusMid : 0.0;
    float energyTarget = blend * perChannelEnergy + (1.0 - blend) * naiveHueEnergy;
    if (naiveHueMid <= p.y) {
        float mid = ((1.0 - hue) * p.y + hue * (midscale * p.z + (1.0 - midscale) * (energyTarget - p.z))) /
                    (1.0 + hue * (1.0 - midscale));
        return vec3(energyTarget - p.z - mid, mid, p.z);
    }
    float mid = ((1.0 - hue) * p.y + hue * (p.x * (1.0 - midscale) + midscale * (energyTarget - p.x))) /
                (1.0 + hue * midscale);
    return vec3(p.x, mid, energyTarget - p.x - mid);
}

vec3 rawrSigmoidRender(RawrSigmoid s, vec3 rec2020) {
    vec3 positive = rawrSigmoidDesaturateNegative(rec2020);
    if (s.config.w < 0.5) {
        // process_loglogistic_per_channel
        vec3 rendering = mat3(s.baseToRendering) * positive;
        vec3 perChannel = vec3(rawrSigmoidCurve(s, rendering.r), rawrSigmoidCurve(s, rendering.g),
                               rawrSigmoidCurve(s, rendering.b));
        uint o = rawrSigmoidOrder(rendering);
        vec3 sorted = rawrSigmoidPreserveHue(rawrSigmoidGather(rendering, o), rawrSigmoidGather(perChannel, o), s.config.z);
        return mat3(s.renderingToBase) * rawrSigmoidScatter(sorted, o);
    }
    // process_loglogistic_rgb_ratio
    float luma = (positive.r + positive.g + positive.b) * RAWR_SIGMOID_ONE_THIRD;
    float mappedLuma = rawrSigmoidCurve(s, luma);
    vec3 pre = luma > 1e-9 ? (mappedLuma / luma) * positive : vec3(mappedLuma);
    float pixelMin = min(min(pre.r, pre.g), pre.b);
    float pixelMax = max(max(pre.r, pre.g), pre.b);
    const float epsilon = 1e-6;
    float borderWhite = (s.curve.x - mappedLuma) / (pixelMax - mappedLuma + epsilon);
    float borderBlack = (s.config.y - mappedLuma) / (pixelMin - mappedLuma - epsilon);
    float border = min(borderWhite, borderBlack);
    float chromaVsMapping = (mappedLuma - pixelMin) / (mappedLuma + epsilon);
    float adjustment = 1.0 / (chromaVsMapping * border + epsilon);
    float hyperbolicChroma = 2.0 * chromaVsMapping / (1.0 - chromaVsMapping * chromaVsMapping + epsilon) * adjustment;
    float hyperbolicZ = sqrt(hyperbolicChroma * hyperbolicChroma + 1.0);
    float chromaFactor = hyperbolicChroma / (1.0 + hyperbolicZ) * border;
    return vec3(mappedLuma) + chromaFactor * (pre - vec3(mappedLuma));
}

#endif
