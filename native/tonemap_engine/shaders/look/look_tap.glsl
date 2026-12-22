// Look engine tap for consumers outside tonemap.comp (the HDR gain map): the same look as the SDR render, on a
// scene-linear colour in the consumer's own linear space.
//   linear -> DWG -> DI -> per-pixel stage (look_stage.glsl) -> look table -> DI -> DWG -> linear
// The look table is the first stage of the look engine's chain (tonemap/look/LookBake.h), sampled
// tetrahedrally like lut/lut3d.glsl. Data packed by tonemap::look::packLookTap (LookPixelStage.h), std430:
//   vec4 toDwg[3], fromDwg[3]   row-major 3x3 consumer linear <-> DaVinci Wide Gamut linear (w unused)
//   uvec4 info                  x: table size n
//   vec4 texel[n^3]             .cube order (R fastest), rgb
// The includer defines RAWR_LOOK_TAP_BINDING and RAWR_LOOK_STAGE_BINDING, and includes color/cst.glsl first.

#include "look_stage.glsl"

layout(std430, binding = RAWR_LOOK_TAP_BINDING) readonly buffer RawrLookTapBuffer {
    vec4 toDwg[3];
    vec4 fromDwg[3];
    uvec4 info;
    vec4 texel[];
} rawrLookTapData;

vec3 rawrLookTapFetch(ivec3 p) {
    uint n = rawrLookTapData.info.x;
    return rawrLookTapData.texel[uint(p.x) + n * (uint(p.y) + n * uint(p.z))].rgb;
}

vec3 rawrLookTapTable(vec3 di) {
    int n = int(rawrLookTapData.info.x);
    vec3 z = clamp(di, 0.0, 1.0) * float(n - 1);
    ivec3 i0 = ivec3(floor(z));
    ivec3 i1 = min(i0 + ivec3(1), ivec3(n - 1));
    vec3 f = z - vec3(i0);
    vec3 c000 = rawrLookTapFetch(i0);
    vec3 c111 = rawrLookTapFetch(i1);
    if (f.r >= f.g) {
        if (f.g >= f.b) {
            vec3 c100 = rawrLookTapFetch(ivec3(i1.x, i0.y, i0.z)), c110 = rawrLookTapFetch(ivec3(i1.x, i1.y, i0.z));
            return c000 + f.r * (c100 - c000) + f.g * (c110 - c100) + f.b * (c111 - c110);
        }
        if (f.r >= f.b) {
            vec3 c100 = rawrLookTapFetch(ivec3(i1.x, i0.y, i0.z)), c101 = rawrLookTapFetch(ivec3(i1.x, i0.y, i1.z));
            return c000 + f.r * (c100 - c000) + f.b * (c101 - c100) + f.g * (c111 - c101);
        }
        vec3 c001 = rawrLookTapFetch(ivec3(i0.x, i0.y, i1.z)), c101 = rawrLookTapFetch(ivec3(i1.x, i0.y, i1.z));
        return c000 + f.b * (c001 - c000) + f.r * (c101 - c001) + f.g * (c111 - c101);
    }
    if (f.b >= f.g) {
        vec3 c001 = rawrLookTapFetch(ivec3(i0.x, i0.y, i1.z)), c011 = rawrLookTapFetch(ivec3(i0.x, i1.y, i1.z));
        return c000 + f.b * (c001 - c000) + f.g * (c011 - c001) + f.r * (c111 - c011);
    }
    if (f.b >= f.r) {
        vec3 c010 = rawrLookTapFetch(ivec3(i0.x, i1.y, i0.z)), c011 = rawrLookTapFetch(ivec3(i0.x, i1.y, i1.z));
        return c000 + f.g * (c010 - c000) + f.b * (c011 - c010) + f.r * (c111 - c011);
    }
    vec3 c010 = rawrLookTapFetch(ivec3(i0.x, i1.y, i0.z)), c110 = rawrLookTapFetch(ivec3(i1.x, i1.y, i0.z));
    return c000 + f.g * (c010 - c000) + f.r * (c110 - c010) + f.b * (c111 - c110);
}

vec3 rawrLookTapMul(vec4 m0, vec4 m1, vec4 m2, vec3 v) { return vec3(dot(m0.xyz, v), dot(m1.xyz, v), dot(m2.xyz, v)); }

// The look table's output as linear DaVinci Wide Gamut (what the tonemaps run on, via Rec.2020).
vec3 rawrLookTapDwg(vec3 lin) {
    vec3 dwg = rawrLookTapMul(rawrLookTapData.toDwg[0], rawrLookTapData.toDwg[1], rawrLookTapData.toDwg[2], lin);
    vec3 di = rawrEncodeTransfer(dwg, RAWR_TF_DAVINCI_INTERMEDIATE);
    if (rawrLookStageActive()) di = rawrLookStageDi(di);
    return rawrDecodeTransfer(rawrLookTapTable(di), RAWR_TF_DAVINCI_INTERMEDIATE);
}

vec3 rawrLookTap(vec3 lin) {
    vec3 dwg = rawrLookTapDwg(lin);
    return rawrLookTapMul(rawrLookTapData.fromDwg[0], rawrLookTapData.fromDwg[1], rawrLookTapData.fromDwg[2], dwg);
}
