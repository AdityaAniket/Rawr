#ifndef RAWR_DHZ_COMMON_GLSL
#define RAWR_DHZ_COMMON_GLSL
// Dehaze estimate passes (Dehaze.h), on the 1/F box-downsampled copy. One push block, one descriptor set.
layout(push_constant) uniform DhzPush {
    uint w, h;        // full size
    uint lw, lh;      // small copy
    uint factor;      // F
    uint radius;      // box window radius of this pass
    uint mode;        // pass specific
    uint srcOff, dstOff;
    uint pass_, shift, bits;  // radix select pass
    float invExposure, strength, distance, eps;
} pc;
layout(std430, binding = 0) buffer DhzV { vec4 V[]; };   // [0, n): small copy (rgb, min) then the coefficients; [n, 2n): a, b
layout(std430, binding = 1) buffer DhzF { float F[]; };  // [0, n): dark channel; [n, 2n), [2n, 3n): scratch
layout(std430, binding = 2) buffer DhzHist { uint hist[]; };
vec4 dhzCoef(uint i) { return V[i]; }
#include "dhz_apply.glsl"
layout(std430, binding = 3) buffer DhzStateBuf { DhzState st; };
layout(std430, binding = 4) buffer DhzPartial { vec4 partial[]; };
layout(std430, binding = 6) buffer DhzDebug { float dbg[]; };

const uint DHZ_CHUNK = 8192u;  // elements per workgroup of the histogram / airlight passes (256 threads x 32)

// Float -> uint with the same order (radix select on the bits).
uint dhzKey(float v) {
    uint b = floatBitsToUint(v);
    return (b & 0x80000000u) != 0u ? ~b : (b | 0x80000000u);
}
float dhzUnkey(uint k) { return uintBitsToFloat((k & 0x80000000u) != 0u ? (k & 0x7fffffffu) : ~k); }
#endif
