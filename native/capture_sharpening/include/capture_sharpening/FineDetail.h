#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>
#include <memory>

#include "rawr/vk/GpuContext.h"

// Fine-detail sharpening: an alternative to the Richardson-Lucy capture sharpening (CaptureSharpening.h) in the
// same slot. It boosts the two finest detail bands of the square-root luma by a fixed frequency curve (about x2.4
// at Nyquist, x1.35 at 0.2 cycles/px), each band gated per pixel by its local energy against the measured noise
// of that band, and applies the result to RGB as a luma ratio. Textured areas get crisper single-pixel detail;
// flat and noise-dominated areas are left alone, so the strength needs no retuning per ISO or frame count.
//
// Domain: the demosaiced, pre-white-balance camera RGB the still pipeline produces (white = 1), written back in
// place. Two passes: a square-root luma plane, then one tiled pass that reads the plane and writes the image.
namespace rawr::capsharp {

// Lens-shading gains the image carries (Camera2 LensShadingMap: row-major grid of [R, G_even, G_odd, B] spanning
// the sensor) and where the image sits on the sensor; the same description chroma denoise takes. The noise model
// holds for the unshaded sensor values: a pixel with green gain g has variance g a x + g^2 b at value x, so the
// gate stays closed on the amplified noise of shaded corners.
struct FineDetailShading {
    const float* gains = nullptr;  // width * height * 4 floats; null = no shading
    std::uint32_t width = 0, height = 0;
    std::uint32_t sensorWidth = 0, sensorHeight = 0;  // 0 = the image spans the whole map
    std::uint32_t cropX = 0, cropY = 0, sensorScale = 1;
    bool valid() const noexcept { return gains && width >= 2u && height >= 2u; }
};

struct FineDetailInfo {
    VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    std::uint32_t width = 0, height = 0;
    // RGBA16F, GENERAL layout, storage usage; read and written in place. Prior writes must be visible to compute
    // reads.
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    float whiteBalance[3] = {1.0f, 1.0f, 1.0f};  // camera RGB gains (only ratios matter)
    float strength = 1.0f;                      // 0 = off, 1 = the fitted curve, up to 2
    // Green-channel noise model of the image, normalised domain (green white balance 1): variance = a * x + b.
    float noiseA = 0.0f, noiseB = 0.0f;
    // Optional: read the model from a GPU buffer instead (two floats a, b at float index noiseModelIndex), e.g. a
    // model measured earlier in the same command buffer. Prior writes must be visible to compute reads.
    VkBuffer noiseModelBuffer = VK_NULL_HANDLE;
    std::uint32_t noiseModelIndex = 0;
    // Optional lens shading (see FineDetailShading); read during record(), not kept.
    FineDetailShading shading;
    // Optional: kFineDetailTimestamps compute-stage timestamps from timingQuery on (start, first luma
    // pass done, end).
    VkQueryPool timingPool = VK_NULL_HANDLE;
    std::uint32_t timingQuery = 0;
    // Scratch budget in pixels of luma plane (2 bytes each, two planes when in strips); larger images run in horizontal strips with the same
    // result, holding two planes. 0 = default (16 Mpx: 12 MP is one strip, ~25 MB).
    std::uint64_t maxStripPixels = 0;
};
inline constexpr std::uint32_t kFineDetailTimestamps = 3;

class FineDetail final {
   public:
    explicit FineDetail(const rawr::vk::GpuContext& gpu);
    ~FineDetail();
    FineDetail(const FineDetail&) = delete;
    FineDetail& operator=(const FineDetail&) = delete;

    // Records both passes and ends with a compute write -> compute/transfer read barrier on the image. Scratch is
    // (re)allocated when the size changes, so a size change requires the previous submission to have completed.
    // Returns false (records nothing) for invalid input.
    bool record(const FineDetailInfo& info);
    std::uint64_t scratchBytes() const noexcept;
    std::uint32_t lastStripCount() const noexcept;
    // Frees the size-dependent scratch (pipelines stay). The previous submission must have completed.
    void releaseScratch() noexcept;

   private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace rawr::capsharp
