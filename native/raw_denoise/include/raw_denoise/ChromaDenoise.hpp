#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vulkan/vulkan.h>

namespace raw_denoise {

// Chroma-first denoise on the demosaiced, pre-white-balance camera-linear RGBA16F image. Luma is left untouched; chroma is denoised on a
// half-resolution variance-stabilised plane with a luma guide, thresholds taken from a measured per-band noise table.
struct ChromaSpirv {
    const uint32_t* words = nullptr;
    size_t wordCount = 0;
};

// Lens-shading gains the input carries (Camera2 LensShadingMap: row-major grid of [R, G_even, G_odd, B]), and where the image sits on the sensor.
// The noise model holds for the unshaded sensor values: with a map, every stage divides by the gain first (corners keep the right noise level).
struct ChromaShading {
    const float* gains = nullptr;  // width * height * 4 floats; null = no shading
    uint32_t width = 0, height = 0;
    uint32_t sensorWidth = 0, sensorHeight = 0;  // 0 = the image spans the whole map
    uint32_t cropX = 0, cropY = 0, sensorScale = 1;
    [[nodiscard]] bool valid() const noexcept { return gains && width >= 2u && height >= 2u; }
    // Gain of the green channels (mean of the two) at a full-resolution image position, the same sampling as the shaders.
    [[nodiscard]] float greenGainAt(float x, float y, uint32_t imageWidth, uint32_t imageHeight) const noexcept;
};

struct ChromaShaders {
    ChromaSpirv mean, bias, pre, atrous, shrink, finish;
    ChromaSpirv bandStats;  // optional: only needed for recordLevelProbe (multiframe inputs)
    ChromaSpirv fit, level;  // optional: only needed for recordMeasure (noise model measured on the GPU) and its merged level step
};

class ChromaNoiseTiles;

// Noise model the GPU measurement left in the shading header (read after the submission finished).
struct ChromaModel {
    float a = 0.0f, b = 0.0f;  // green-channel variance = a * x + b
    float level = 1.0f;        // merged level multiplier applied (1 = none)
    bool valid = false;        // false: the image could not be measured, the fallback model was used
};

// Ceiling on a measured noise model's b / a: 4x the highest normal measurement (0.0485, a Nexus 6 single at ISO 1280), far below the
// fit's failures (3.3 on a clean ISO 50 merge whose dark areas are all texture). Too low only leaves a little chroma noise in the deepest
// shadows; no ceiling lets such a fit wipe their colour.
inline constexpr float kMaxNoiseCrossover = 0.2f;

// Ceiling on a multiframe merge's noise model (ChromaParams::noiseCeiling), as a multiple of the merge's own noise model (burst fit divided by
// the frames merged). The image measurement cannot tell fine texture from noise on a clean merge: on a bracketed one (+4 EV) it read 700x the
// merge's model and took the colour out of fine detail. Most merges measure 2.5-6.5x their model and are not touched by 8x; limiting the
// others (9-40x) leaves slightly more colour grain.
inline constexpr float kMergedNoiseCeilingFactor = 8.0f;
// The same ceiling for a merged DNG developed again, where the burst fit is gone: a multiple of the file's green NoiseProfile slope, which is
// measured from the merged mosaic and so already sits well above the burst fit.
inline constexpr float kMergedDngNoiseCeilingFactor = 2.0f;

struct ChromaParams {
    // Green-channel noise model of the image being denoised, normalised domain: variance = a * x + b.
    float noiseA = 0.0f;
    float noiseB = 0.0f;
    std::array<float, 3> whiteBalance{1.0f, 1.0f, 1.0f};
    int scales = 6;           // half-resolution a-trous scales (1..6)
    float threshold = 1.0f;   // multiplier on the measured band noise (garrote threshold)
    float chromaEdge = 0.2f;  // edge stop on chroma differences
    float guideEdge = 1.0f;   // edge stop on luma differences (VST units^-2)
    float upsampleEdge = 30.0f;  // luma-guided chroma upsample: nearly nearest-in-luma (disjoint-burst tests: fewer edge errors, no blockiness)
    float lumaThreshold = 1000.0f;  // multiplier on the threshold of chroma bands 3-6; very large = those detail bands are discarded (edge-stopped smooth chroma; measured: removes mid/coarse colour mottling, nothing real lost)
    float lumaReference = -1.0f;  // colour ratios follow luma structure only: < 0 = Wiener-gated (local luma energy vs noise, threshold lumaFine); >= 0 = per-pixel soft threshold in noise units; 1e9 = plain smooth luma
    float keepReal = 36.0f;      // pixels whose chroma differs from the smoothed neighbourhood by more than ~4 measured noise sigmas (squared threshold) keep their own colour (0 = off)
    bool mergedInput = false;    // input is a multiframe merge: merged band noise shape, no black-clip bias correction
    float clipBias = 1.0f;       // black-clip bias correction for single frames (0 = off)
    float lumaFine = 2.0f;       // Wiener threshold of the luma fine band (luma reference for the colour ratios)
    // A measured model keeps b <= maxCrossover * a (b / a = the level where read noise equals shot noise, normalised). Normal shots measure
    // 0-0.05 (16 cameras, noisiest frames); a fit fooled by texture-only shadows returned 3.3 and turned them neon green. 0 = no ceiling.
    float maxCrossover = kMaxNoiseCrossover;
    // Largest slope a the denoise may use, after the merged level step; b is scaled down with a. 0 = none. Set for merged inputs whose noise is
    // known from elsewhere (kMergedNoiseCeilingFactor); the level probe itself is not affected.
    float noiseCeiling = 0.0f;
    // Working memory: half-resolution planes, 7 bytes per input pixel (9 with the single-frame clip-bias correction). Images whose planes exceed
    // the budget are processed in horizontal strips that overlap by stripHalo half-resolution rows on each side; with the full reach of the
    // filters (133 rows) the output is identical to one pass over the whole image.
    // 0 = the footprint of the wavelet denoise this replaced (four RGBA16F tiles): 128 MiB for single frames (7 scales, 2044^2 tiles), 84 MiB for
    // merged images (5 scales, 1660^2). 12 MP fits in one strip either way; 50 MP takes about five.
    uint64_t scratchBudgetBytes = 0;
    uint32_t stripHalo = 136;
    uint32_t probeMaxTiles = 2000;  // merged level probe: tiles measured per band (every stride-th 16x16 tile; m within 1% of all tiles); 0 = all
    ChromaShading shading{};
    // The noise model was measured in this command buffer by recordMeasure() (and recordLevelProbe() for merges): record() and
    // recordLevelProbe() use it in place and ignore noiseA / noiseB. The shading, image size and white balance must be the same in all calls.
    bool gpuNoiseModel = false;
};

class ChromaDenoise {
   public:
    ChromaDenoise(VkPhysicalDevice physicalDevice, VkDevice device, ChromaShaders shaders);
    ~ChromaDenoise();
    ChromaDenoise(const ChromaDenoise&) = delete;
    ChromaDenoise& operator=(const ChromaDenoise&) = delete;

    // src and dst are distinct RGBA16F GENERAL images owned by the caller; one submit covers everything. Descriptor sets are rewritten,
    // so the previous record() must have finished executing.
    void record(VkCommandBuffer command, VkImageView srcView, VkImageView dstView, uint32_t width, uint32_t height,
                const ChromaParams& params, VkQueryPool timingPool = VK_NULL_HANDLE, uint32_t firstQuery = 0);

    // Stills without a host round trip: fit the noise model to the tile statistics recorded by `tiles` (same command buffer, before this) on the
    // GPU; with params.gpuNoiseModel = true, the recordLevelProbe() and record() calls that follow use it. noiseA / noiseB are the fallback kept
    // when the image cannot be measured. kappa: fine-band response (0.42 single frames, 0.58 merges). Needs ChromaShaders::fit.
    void recordMeasure(VkCommandBuffer command, const ChromaNoiseTiles& tiles, uint32_t width, uint32_t height, const ChromaParams& params,
                       float kappa);
    // The model record() used, once the submission has finished (valid only after recordMeasure).
    ChromaModel measuredModel() const;

    // Multiframe merges: noise level multiplier m (1 = the model in `params` is right) measured from the first two chroma detail bands of the image
    // itself, compared with the fixed band table. With params.gpuNoiseModel the GPU applies it to the measured model (a, b times m^2) in place.
    // Otherwise: call recordLevelProbe() (params.mergedInput = true, initial noiseA/noiseB), submit, wait, then levelMultiplier(); denoise with
    // noiseA * m^2 and noiseB * m^2. Needs ChromaShaders::bandStats (and ::level for the GPU step).
    void recordLevelProbe(VkCommandBuffer command, VkImageView srcView, uint32_t width, uint32_t height, const ChromaParams& params);
    float levelMultiplier() const;
    // The unmapped probe reading behind levelMultiplier() (1 = the 4-frame table level; diagnostics).
    float levelReading() const;
    // Strips used by the last record() (1 = whole image).
    uint32_t lastStripCount() const noexcept;

   private:
    struct Impl;
    Impl* impl_ = nullptr;
};

}  // namespace raw_denoise
