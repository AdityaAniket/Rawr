// Shared declarations for the fine-detail sharpening passes (FineDetail.h).
// The image is the demosaiced, pre-white-balance camera RGB (white = 1); luma
// is taken after white balance, normalised so green = 1 (the noise model's domain).

layout(push_constant) uniform FdPush {
    ivec2 size;        // image width, height
    ivec2 core;        // rows [x, y) the main pass writes (this strip)
    ivec2 ctx;         // rows [x, y) held by the luma plane of this strip
    uint plane;        // luma plane of this strip (0 or 1)
    uint noiseIndex;   // float index of the noise model (a, b) in noiseModel[]
    vec4 lumaWeights;  // rgb: Rec.709 weights times the white balance (green = 1); a: unused
    float strength;    // 0 = off, 1 = the fitted curve
    float pad0, pad1, pad2;
} pc;

layout(set = 0, binding = 0, rgba16f) uniform image2D rgbImage;
layout(set = 0, binding = 1, rgba16f) uniform image2D lumaPlane[2];  // 4 horizontal pixels per texel
layout(set = 0, binding = 2, std430) readonly buffer NoiseModel {
    float noiseModel[];  // green-channel variance = a * x + b
};
// Green lens-shading gain on a grid spanning the image (node i at x = i (W - 1) / (gx - 1)); gx < 2: no shading.
layout(set = 0, binding = 3, std430) readonly buffer ShadingGrid {
    uvec4 shadingDims;  // gx, gy, unused, unused
    float shadingGain[];
};

float greenShading(ivec2 p) {
    if (shadingDims.x < 2u || shadingDims.y < 2u) return 1.0;
    const vec2 g = vec2(p) / vec2(max(pc.size - 1, ivec2(1))) * vec2(shadingDims.xy - 1u);
    const uvec2 p0 = min(uvec2(g), shadingDims.xy - 2u);
    const vec2 f = g - vec2(p0);
    const uint i = p0.y * shadingDims.x + p0.x;
    return mix(mix(shadingGain[i], shadingGain[i + 1u], f.x),
               mix(shadingGain[i + shadingDims.x], shadingGain[i + shadingDims.x + 1u], f.x), f.y);
}
