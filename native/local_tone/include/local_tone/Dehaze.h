#pragma once

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>
#include <memory>

#include "local_tone/ExposureFusion.h"  // ImageRef
#include "local_tone/LocalLaplacian.h"  // LlfPhaseHook
#include "rawr/vk/GpuContext.h"

// Haze removal for the Dynamic Range stage, before the local Laplacian. GPU implementation of
// darktable's haze removal (src/iop/hazeremoval.c, guided_filter.c; He, Sun, Tang, "Single
// Image Haze Removal Using Dark Channel Prior", TPAMI 2011, and "Guided Image Filtering", ECCV 2010), with
// the estimate on a 1/F box-downsampled copy and the Fast Guided Filter (He & Sun 2015) back to full size:
// - small copy: F x F box average (trailing rows / columns dropped);
// - airlight A: mean RGB of the pixels whose box-min dark channel (radius w1) is >= its 95% quantile and
//   whose R + G + B is >= the 95% quantile among those (exact quantiles: radix select on the float bits,
//   no sort); distance_max = -1.125 ln(dark quantile); A is then made colourless, the mean of its channels
//   on all three (white atmospheric veil for white-balanced input: Tarel & Hautiere, "Fast Visibility
//   Restoration from a Single Color or Gray Level Image", ICCV 2009; darktable keeps A's colour, and
//   subtracting a coloured veil turns dark pixels next to highlights the complementary colour, i.e. blue
//   under warm light; ours: the veil level is the plain channel mean);
// - m = min_c(I_c / A_c), box min then box max (radius w1); colour guided filter (radius w2, eps 0.025)
//   with box-averaged coefficients (a_r, a_g, a_b, b);
// - full size: bilinear coefficients, haze = a . I + b, t = max(1 - strength haze, t_min),
//   t_min = clamp(exp(-distance distance_max), 1/1024, 1), out = (I - A) / t + A.
// Windows: darktable's adaptive formula on the small copy, w1 = 2 + ceil(4 s), w2 = 3 + ceil(6 s),
// s = min(1, long edge / 4000) (hazeremoval.c params v3 "adaptive" wscale; ours: 4000 px = 12 MP long edge).
//
// The estimate is one extra full-size read (the box average). The recovery itself has no pass of its own
// when the local Laplacian runs: pass view() to LlfAnalyseInfo / LlfApplyInfo and its full-size passes
// recover each pixel on the fly. recordApply() is the standalone recovery (Dynamic Range off).
namespace rawr::local_tone {

struct DehazeParams {
    float strength = 0.0f;       // >= 0; 0 = off (no work)
    float distance = 0.2f;       // 0..1, limits the recovery by depth (t_min)
    float exposure = 1.0f;       // stored image = exposure x the scale the estimate expects: white-balanced
                                 // camera RGB with sensor white at 1 (darktable runs haze removal after white
                                 // balance and before exposure); A follows the stored scale
    std::uint32_t factor = 4;    // F
};
inline bool dehazeActive(const DehazeParams& p) noexcept { return p.strength > 0.0f && p.exposure > 0.0f; }

// What the local Laplacian's passes need to recover pixels (valid after the estimate is recorded).
struct DehazeView {
    VkBuffer coefficients = VK_NULL_HANDLE;  // small copy, vec4 (a_r, a_g, a_b, b)
    VkBuffer state = VK_NULL_HANDLE;         // airlight, t_min
    std::uint32_t smallWidth = 0, smallHeight = 0;
    float strength = 0.0f, invExposure = 1.0f;
};

struct DehazeStats {  // host readback of the estimate (tests, diagnostics)
    std::array<float, 3> airlight{};
    float critHaze = 0, critBright = 0, distanceMax = 0, tmin = 1;
    std::uint32_t w1 = 0, w2 = 0, smallWidth = 0, smallHeight = 0;
};

class DehazeProcessor final {
   public:
    static constexpr std::uint32_t kMaxSlots = 4;
    explicit DehazeProcessor(const rawr::vk::GpuContext& gpu, std::uint32_t slots = 1);
    ~DehazeProcessor();
    DehazeProcessor(const DehazeProcessor&) = delete;
    DehazeProcessor& operator=(const DehazeProcessor&) = delete;

    // The estimate; `image` (RGBA16F, GENERAL) must be visible to compute reads. Ends with a compute
    // write -> compute read barrier. False (nothing recorded) when inactive or invalid.
    bool recordEstimate(VkCommandBuffer cmd, std::uint32_t width, std::uint32_t height, const ImageRef& image,
                        const DehazeParams& params, std::uint32_t slot = 0, const LlfPhaseHook& hook = {});
    DehazeView view(std::uint32_t slot = 0) const;
    // Standalone recovery in place; debugTransmission: optional width x height floats. secondTarget (optional,
    // a distinct image of the same size holding another copy of the scene) is recovered with the target's
    // transmission. Records with its own descriptor set, so it may follow the estimate in one command buffer.
    // estimateSlot: whose estimate to use when not `slot`'s own, e.g. the previous frame's (same queue, same size).
    // That frame may still be in flight; a slot's next estimate waits on the GPU for its readers, and buffers replaced
    // by a size change live until the slot's estimate after that.
    static constexpr std::uint32_t kOwnEstimate = ~0u;
    bool recordApply(VkCommandBuffer cmd, const ImageRef& target, std::uint32_t slot = 0,
                     VkBuffer debugTransmission = VK_NULL_HANDLE, const ImageRef& secondTarget = {},
                     std::uint32_t estimateSlot = kOwnEstimate);
    DehazeStats readStats(std::uint32_t slot = 0) const;  // after the estimate completed
    std::uint64_t deviceBytes(std::uint32_t slot = 0) const;
    // Frees every slot's scratch (pipelines stay); the next estimate reallocates. No work may be in flight.
    void releaseScratch();

   private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace rawr::local_tone
