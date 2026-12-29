#ifndef RAWR_LLF_COMMON_GLSL
#define RAWR_LLF_COMMON_GLSL
// Local Laplacian passes (local_tone/LocalLaplacian.h). One push block, one
// descriptor set; every pyramid lives in one buffer with per-level offsets.
layout(push_constant) uniform LlfPush {
    uint level;     // this pass: pyramid level it reads / writes (see each shader)
    uint top;       // coarsest level (1 px)
    uint width;     // full resolution
    uint height;
    uint anchors;   // K
    uint flags;     // bit 0: debug gain; 1: coarse level is the Gaussian one; 2: apply passes also write the second target
    float lo;       // anchor k at lo + k * delta (stops)
    float delta;
    float sigma;    // remap curve (vkdt llap)
    float bright;
    float dark;
    float detail;
    float eps;      // guided upsample regulariser
    float histLo;   // log2 luminance histogram: bin = (u - histLo) * histScale
    float histScale;
    uint histBins;
    uint base;      // filter base level
    uint rStride;   // R entries per batch of 4 anchors
    uint dhzW, dhzH;  // dehaze small copy (Dehaze.h), when dhzStrength > 0
    float dhzStrength;
    float toe;      // Rawr 17U fork: EV taken off the darkest tones of the result (llfToe); 0 = none
    uint keepX;     // Rawr 17U fork: the picture inside the image, first | end << 16 per axis (llfKept); 0 = all of it
    uint keepY;
    vec4 luma;      // RGB -> Y weights; w: dehaze stored -> estimate scale
} pc;

struct LlfLevel {
    uint w, h;
    uint g;       // offset into G (Gaussian pyramid of log2 luminance, levels 1 and up; level 0 is U)
    uint a;       // offset into A (the output pyramid, already collapsed from the top)
    uint r;       // offset into R (remapped pyramids, 4 anchors per entry; batch b at + b * rStride)
    uint mx, my;  // offsets into M (1D normalised-convolution mass per column / row)
    uint pad;
};

layout(std430, binding = 0) buffer LlfG { float G[]; };
// Level 0 (u, full resolution) has a buffer of its own. With all levels in one, a 8192 x 6144 photo needs
// 2^28 + 4 bytes, and the Adreno 750 does not reach the last value, the 1-pixel residual: the photo came out
// brighter by its mean log luminance (5 stops).
layout(std430, binding = 12) buffer LlfU { float U[]; };
#ifdef LLF_BASE0  // passes that read level 0 as their fine level
#define LLF_FINE(s, i) U[i]
#else
#define LLF_FINE(s, i) G[(s).g + (i)]
#endif
layout(std430, binding = 1) buffer LlfA { float A[]; };
#ifdef LLF_HALF
layout(std430, binding = 2) buffer LlfR { uvec2 R[]; };
// Manual half -> float (exact for normals and subnormals: rebias by multiplying with 2^112), so the
// compiler cannot treat the arithmetic that follows as half precision.
vec2 llfUnpackHalf(uint v) {
    uvec2 h = uvec2(v & 0xffffu, v >> 16);
    vec2 m = uintBitsToFloat((h & 0x7fffu) << 13) * 5.192296858534828e33;
    return mix(m, -m, notEqual(h & 0x8000u, uvec2(0u)));
}
vec4 loadR(uint i) { uvec2 v = R[i]; return vec4(llfUnpackHalf(v.x), llfUnpackHalf(v.y)); }
// packHalf2x16's rounding is implementation-defined: the Adreno 840 driver truncates, which biases the
// pyramid (measured: 0.013 EV mean vs 0.0002 on MoltenVK). Pick the nearest of the neighbouring halves.
uint llfHalfRN(float v) {
    uint h = packHalf2x16(vec2(v, 0.0)) & 0xffffu;
    if ((h & 0x7fffu) >= 0x7c00u) return h;  // inf / nan
    uint up = h + 1u, dn = (h & 0x7fffu) != 0u ? h - 1u : h;
    float e = abs(llfUnpackHalf(h).x - v), eu = abs(llfUnpackHalf(up).x - v), ed = abs(llfUnpackHalf(dn).x - v);
    return eu < e && eu <= ed ? up : (ed < e ? dn : h);
}
void storeR(uint i, vec4 v) {
    R[i] = uvec2(llfHalfRN(v.x) | (llfHalfRN(v.y) << 16), llfHalfRN(v.z) | (llfHalfRN(v.w) << 16));
}
#else
layout(std430, binding = 2) buffer LlfR { vec4 R[]; };
vec4 loadR(uint i) { return R[i]; }
void storeR(uint i, vec4 v) { R[i] = v; }
#endif
layout(std430, binding = 3) readonly buffer LlfM { float M[]; };
layout(std430, binding = 4) readonly buffer LlfLevels { LlfLevel lv[]; };
layout(std430, binding = 5) buffer LlfHist { uint hist[]; };
layout(std430, binding = 6) buffer LlfDebug { float dbg[]; };
layout(std430, binding = 8) buffer LlfCoef { vec2 C[]; };
layout(std430, binding = 9) readonly buffer LlfDhzCoef { vec4 DC[]; };
vec4 dhzCoef(uint i) { return DC[i]; }
#include "dhz_apply.glsl"
layout(std430, binding = 10) readonly buffer LlfDhzState { DhzState dhz; };

// The pixel the filter sees: dehazed on the fly when dehaze is on (no full-size pass of its own).
// t: the transmission used (1 without dehaze).
vec3 llfPixelT(vec3 rgb, ivec2 q, out float t) {
    t = 1.0;
    if (pc.dhzStrength <= 0.0) return rgb;
    return dhzRecover(rgb, q, uvec2(pc.width, pc.height), uvec2(pc.dhzW, pc.dhzH), pc.dhzStrength, pc.luma.w,
                      dhz.A.rgb, dhz.tmin, t);
}
vec3 llfPixel(vec3 rgb, ivec2 q) {
    float t;
    return llfPixelT(rgb, q, t);
}

// Rawr 17U fork: the pixel of the picture that stands for q: q itself, or the picture's edge outside it (pc.keepX, keepY).
ivec2 llfKept(ivec2 q) {
    ivec2 k0 = ivec2(pc.keepX & 0xffffu, pc.keepY & 0xffffu), k1 = ivec2(pc.keepX >> 16, pc.keepY >> 16);
    return k1.x > k0.x && k1.y > k0.y ? clamp(q, k0, k1 - 1) : q;
}

float llfLogLuma(vec3 rgb) { return log2(max(dot(rgb, pc.luma.rgb), 1.0 / 65536.0)); }

// [1 3 3 1] / 8 tap i of the centred decimation (output x between inputs 2x, 2x + 1).
float llfK4(int i) { return (i == 0 || i == 3) ? 0.125 : 0.375; }

// vkdt llap remap of c = x - anchor (stops), for 4 anchors at once (src/pipe/modules/llap/curve.comp).
vec4 llfCurve(vec4 c) {
    float s = pc.sigma;
    bvec4 pos = greaterThan(c, vec4(0.0));
    vec4 ss = mix(vec4(-s), vec4(s), pos);
    vec4 slope = mix(vec4(pc.dark), vec4(pc.bright), pos);
    vec4 tail = ss + slope * (c - ss);
    vec4 t = clamp(c / (2.0 * ss), 0.0, 1.0);
    vec4 bezier = ss * 2.0 * (1.0 - t) * t + t * t * (ss + ss * slope);
    vec4 v = mix(bezier, tail, greaterThan(abs(c), vec4(2.0 * s)));
    if (pc.detail != 0.0) v += pc.detail * c * exp(-c * c / (2.0 * s * s / 3.0));
    return v;
}

// Rawr 17U fork: the blacks kept down while Shadows lifts the rest. v: log2 luminance after the filter (as rendered);
// nothing from -3 up (about 90 of 255 with RAWR NTRL), all of pc.toe from -6 down (about 15). Always monotonic.
float llfToe(float v) {
    if (pc.toe <= 0.0) return 0.0;
    float d = clamp((-3.0 - v) / 3.0, 0.0, 1.0);
    return -pc.toe * d * d * (3.0 - 2.0 * d);
}

const uint LLF_DEBUG = 1u, LLF_COARSE_G = 2u, LLF_TARGET2 = 4u;

vec4 llfAnchorsAt(uint a0) { return pc.lo + pc.delta * (float(a0) + vec4(0.0, 1.0, 2.0, 3.0)); }

// Interpolation weights of anchors a0..a0+3 for Gaussian value g (Aubry et al. 2014).
vec4 llfWeightsAt(float g, uint a0) {
    float kmax = float(pc.anchors) - 1.0;
    float t = clamp((g - pc.lo) / pc.delta, 0.0, kmax);
    float k0 = min(floor(t), kmax - 1.0);
    float fr = t - k0;
    vec4 k = float(a0) + vec4(0.0, 1.0, 2.0, 3.0);
    return mix(vec4(0.0), vec4(1.0 - fr), equal(k, vec4(k0))) + mix(vec4(0.0), vec4(fr), equal(k, vec4(k0 + 1.0)));
}
// The batches holding that pair: usually one, two when it straddles them.
uvec2 llfBatches(float g) {
    float kmax = float(pc.anchors) - 1.0;
    uint k0 = uint(min(floor(clamp((g - pc.lo) / pc.delta, 0.0, kmax)), kmax - 1.0));
    return uvec2(k0, k0 + 1u) >> 2u;
}

// Centred linear expansion of coarse level c at fine pixel p (0.75 / 0.25, edge clamped).
void llfUpTaps(LlfLevel c, ivec2 p, out uint i00, out uint i10, out uint i01, out uint i11) {
    int ax = p.x >> 1, ay = p.y >> 1;
    int nx = clamp((p.x & 1) != 0 ? ax + 1 : ax - 1, 0, int(c.w) - 1);
    int ny = clamp((p.y & 1) != 0 ? ay + 1 : ay - 1, 0, int(c.h) - 1);
    i00 = uint(ay) * c.w + uint(ax);
    i10 = uint(ay) * c.w + uint(nx);
    i01 = uint(ny) * c.w + uint(ax);
    i11 = uint(ny) * c.w + uint(nx);
}
vec4 llfUpR(LlfLevel c, uint r, ivec2 p) {
    uint i00, i10, i01, i11;
    llfUpTaps(c, p, i00, i10, i01, i11);
    vec4 r0 = 0.75 * loadR(r + i00) + 0.25 * loadR(r + i10);
    vec4 r1 = 0.75 * loadR(r + i01) + 0.25 * loadR(r + i11);
    return 0.75 * r0 + 0.25 * r1;
}
// Base-level output coefficient (per-anchor interpolation): the remapped base pixel is pointwise in u; c = the
// base + 1 level.
float llfBaseTerm(float u, LlfLevel c, ivec2 p) {
    uvec2 range = llfBatches(u);
    float sum = 0.0;
    for (uint b = range.x; b <= range.y; ++b)
        sum += dot(llfWeightsAt(u, b * 4u), llfCurve(vec4(u) - llfAnchorsAt(b * 4u)) - llfUpR(c, c.r + b * pc.rStride, p));
    return sum;
}
// Coarse output level: the input's residual (Gaussian top) or an already collapsed accumulator level.
float llfUpOut(LlfLevel c, ivec2 p) {
    uint i00, i10, i01, i11;
    llfUpTaps(c, p, i00, i10, i01, i11);
    float r0, r1;
    if ((pc.flags & LLF_COARSE_G) != 0u) {
        r0 = 0.75 * G[c.g + i00] + 0.25 * G[c.g + i10];
        r1 = 0.75 * G[c.g + i01] + 0.25 * G[c.g + i11];
    } else {
        r0 = 0.75 * A[c.a + i00] + 0.25 * A[c.a + i10];
        r1 = 0.75 * A[c.a + i01] + 0.25 * A[c.a + i11];
    }
    return 0.75 * r0 + 0.25 * r1;
}
#endif
