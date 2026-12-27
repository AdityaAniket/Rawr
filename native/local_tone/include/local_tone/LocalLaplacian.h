#pragma once

#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>

#include "local_tone/ExposureFusion.h"  // ImageRef
#include "rawr/vk/GpuContext.h"

// Local Laplacian "Dynamic Range" stage: a per-pixel gain applied in place to a
// scene-linear RGBA16F image before the tone curve. GPU implementation of:
// - Paris, Hasinoff, Kautz, "Local Laplacian Filters" (SIGGRAPH 2011) on log2
//   luminance, evaluated with Aubry et al., "Fast Local Laplacian Filters"
//   (ACM TOG 2014): K anchor brightnesses, each remapped image gets its own
//   Laplacian pyramid, and each output coefficient interpolates between the two
//   anchors around the input's Gaussian value at that level.
// - Remap curve from vkdt llap (slope 1 near the anchor, Bezier into linear
//   tails, optional mid-tone detail bump).
// - Auto range: Durand & Dorsey 2002, beta = min(1, target / base range), the
//   base range being the 0.5..99.5 percentile span of a coarse Gaussian level.
// - Burt & Adelson pyramid, centred [1 3 3 1] / 8 kernel, normalised
//   convolution (Knutsson & Westin 1993) so borders and odd sizes carry mass.
// Output gain = 2^(u_out - u_in), applied to RGB (ratios kept).
//
// Two submissions per still: recordAnalyse() builds log luminance, its
// Gaussian pyramid and the statistics; after it completes readStats() +
// llfPlan() give the anchors and curve; recordApply() runs the filter. A
// viewfinder can apply with the previous frame's plan: readStats() before
// recording (the slot's previous command buffer has completed), then
// recordAnalyse() and recordApply() into one command buffer (each records
// with its own descriptor set).
//
// baseLevel > 0 (ours, not in the published method) runs the filter on
// Gaussian level baseLevel instead of full resolution and brings the log gain
// back up with a fast guided upsample (He & Sun 2015): per base-level pixel a
// linear fit of log gain against base-level log luminance over a 3x3 Gaussian
// window, bilinearly interpolated, evaluated at the full-resolution log
// luminance.
namespace rawr::local_tone {

struct DehazeView;  // local_tone/Dehaze.h

// Luminance weights. The app's working space is AP1: Y row of the AP1 -> XYZ
// matrix (ACES S-2014-004). Rec.2020 weights (ITU-R BT.2020) for Rec.2020 input.
inline constexpr std::array<float, 3> kAp1Luma{0.2722287f, 0.6740818f, 0.0536895f};
inline constexpr std::array<float, 3> kRec2020Luma{0.2627f, 0.6780f, 0.0593f};

// Defaults (sigma_r from Paris et al. 2011) + the Dynamic Range level targets. Sliders -100..100.
struct LlfParams {
    bool autoRange = true;
    float target = 8.0f;                      // stops of base range kept (Soft/Medium/Strong: placeholders)
    float shadows = 0.0f, highlights = 0.0f;  // flatten the bright-surround / dark-surround tail
    float detail = 0.0f;                      // mid-tone detail bump
    float sigma = 1.3219281f;                 // log2(2.5): Paris et al. tone-mapping sigma_r
    float toe = 0.0f;  // Rawr 17U fork: EV taken off the darkest tones after the filter (llf_common.glsl, llfToe), 0..2
};
inline bool llfNeutral(const LlfParams& p) noexcept {
    return !p.autoRange && p.shadows == 0.0f && p.highlights == 0.0f && p.detail == 0.0f;
}

// From recordAnalyse: lo/hi = 0.1 / 99.9 percentiles of log2 luminance over
// every 7th pixel (histogram, interpolated inside the bin, not an exact sort),
// baseRange = Durand & Dorsey base range in stops (exact: the coarse level is
// read back and sorted).
struct LlfStats {
    float lo = 0.0f, hi = 0.0f, baseRange = 0.0f;
    bool valid = false;
};

// Temporal smoothing of the statistics for the frame-by-frame paths (viewfinder, video). The plan is a function
// of per-frame percentiles that move with sensor noise, hand motion and auto exposure, and its range scale beta
// sets how strongly dark regions are lifted relative to their surround: a 1% wobble of the base range moves a
// region 6 stops below its surround by 0.04 EV, visible as a flicker. Content-dependent tone curves flicker when
// their image statistics change from frame to frame; the remedy in video tone mapping is a causal low-pass filter
// of those statistics, a leaky integrator phi~(t) = a phi(t) + (1 - a) phi~(t - 1) (Eilertsen, Mantiuk, Unger,
// "A comparative review of tone-mapping algorithms for high dynamic range video", Computer Graphics Forum 36(2),
// 2017, eq. 10 - 11; Kang, Uyttendaele, Winder, Szeliski, "High Dynamic Range Video", SIGGRAPH 2003, filter the
// photographic operator's geometric mean over a fixed number of frames). Here the filter runs on lo, hi and
// log2(base range): stops, the log domain the plan works in. The time constant and the reset (a jump beyond the
// threshold, i.e. a scene cut or a lighting change, is followed at once; also after a size change or a skipped
// frame) are ours. Stills do not use it: their plan stays the exact function of the image.
struct LlfSmoothing {
    float timeConstant = 0.2f;   // seconds; 0 = off
    float cutStops = 1.0f;       // a jump of lo, hi or log2 base range beyond this restarts the filter
};
class LlfStatsFilter final {
   public:
    explicit LlfStatsFilter(const LlfSmoothing& config = {}) noexcept : config_(config) {}
    void reset() noexcept { valid_ = false; }
    // The filtered statistics after seeing `raw`, dtSeconds after the previous call.
    LlfStats update(const LlfStats& raw, float dtSeconds) noexcept {
        if (!raw.valid || !(raw.baseRange > 0.0f)) {
            valid_ = false;
            return raw;
        }
        const float range = std::log2(raw.baseRange);
        const bool cut = !valid_ || std::abs(raw.lo - lo_) > config_.cutStops || std::abs(raw.hi - hi_) > config_.cutStops ||
                         std::abs(range - range_) > config_.cutStops;
        if (cut || !(config_.timeConstant > 0.0f)) {
            lo_ = raw.lo;
            hi_ = raw.hi;
            range_ = range;
        } else {
            const float a = 1.0f - std::exp(-std::clamp(dtSeconds, 0.0f, 1.0f) / config_.timeConstant);
            lo_ += a * (raw.lo - lo_);
            hi_ += a * (raw.hi - hi_);
            range_ += a * (range - range_);
        }
        valid_ = true;
        LlfStats out = raw;
        out.lo = lo_;
        out.hi = hi_;
        out.baseRange = std::exp2(range_);
        return out;
    }

   private:
    LlfSmoothing config_;
    bool valid_ = false;
    float lo_ = 0.0f, hi_ = 0.0f, range_ = 0.0f;
};

// Anchor placement (Aubry et al. 2014) + remap curve parameters (vkdt llap
// curve, Durand & Dorsey 2002 range compression).
struct LlfPlan {
    float lo = 0.0f, delta = 1.0f;
    std::uint32_t anchors = 0;  // K, 8..64
    float sigma = 1.3219281f, bright = 1.0f, dark = 1.0f, detail = 0.0f, beta = 1.0f;
    float toe = 0.0f;  // Rawr 17U fork
};
inline LlfPlan llfPlan(const LlfStats& s, const LlfParams& p) noexcept {
    LlfPlan out{};
    const double lo = s.lo, hi = std::max<double>(s.hi, lo + 0.5);
    const double step = p.sigma / 2.0;
    const double k = std::ceil((hi - lo) / step) + 1.0;
    out.anchors = static_cast<std::uint32_t>(std::min(64.0, std::max(8.0, k)));
    out.lo = static_cast<float>(lo);
    out.delta = static_cast<float>((hi - lo) / double(out.anchors - 1));
    const float beta = p.autoRange ? std::min(1.0f, p.target / std::max(s.baseRange, 1e-3f)) : 1.0f;
    out.sigma = p.sigma;
    out.beta = beta;
    out.detail = p.detail / 100.0f;
    out.toe = std::min(2.0f, std::max(0.0f, p.toe));
    out.bright = std::max(0.0f, beta * (1.0f - p.shadows / 100.0f));
    out.dark = std::max(0.0f, beta * (1.0f + p.highlights / 100.0f));
    return out;
}

// True when the plan's remap is the identity (the scene is within the level's range, no Shadows / Highlights /
// Detail): the remap curve then reduces to c, so the filter's gain is exactly 1 (fp32) and the apply can be skipped.
// Measured on the GPU: fp16 pyramids leave up to 0.003 EV of rounding noise instead, so skipping is the exact
// result. The tolerance keeps a skip-to-filter switch within 0.001 EV for regions 10 stops from their surround.
inline bool llfPlanIsIdentity(const LlfPlan& p) noexcept {
    constexpr float kTol = 1e-4f;
    return p.toe == 0.0f && p.detail == 0.0f && p.beta >= 1.0f - kTol && std::abs(p.bright - 1.0f) <= kTol &&
           std::abs(p.dark - 1.0f) <= kTol;
}

struct LlfConfig {
    std::uint32_t baseLevel = 0;  // 0 = full resolution (published method); 1 = 1/2, 2 = 1/4 per axis
    bool halfPyramid = true;      // remapped pyramids stored as fp16 (anchor-relative); else fp32
    float guideEps = 0.01f;       // guided upsample regulariser, stops^2 (baseLevel > 0)
};

// Called after each pass group with the command buffer being recorded;
// returns the command buffer to continue in (a profiler writes a timestamp
// and returns the same one; a host benchmark may submit and start another).
using LlfPhaseHook = std::function<VkCommandBuffer(VkCommandBuffer, const char* phase)>;

// Rawr 17U fork: the picture inside an image that also holds rows or columns the sensor left blank (x1, y1: one past the
// last). Outside it the filter sees the picture's edge repeated. All zero: the whole image is the picture.
struct LlfKeep {
    std::uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};

struct LlfAnalyseInfo {
    VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    std::uint32_t width = 0, height = 0;
    ImageRef image;  // RGBA16F scene linear, GENERAL, compute reads visible
    std::array<float, 3> luma = kAp1Luma;
    const DehazeView* dehaze = nullptr;  // recorded estimate: the filter sees the dehazed image
    std::uint32_t slot = 0;
    LlfKeep keep;
    LlfPhaseHook hook;
};

struct LlfApplyInfo {
    VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    std::uint32_t width = 0, height = 0;  // must match the slot's last analyse
    ImageRef target;                      // receives the gain in place (same image as analysed)
    // Optional, a distinct image of the same size (another copy of the scene, e.g. the SDR display copy): receives
    // the same gain and, with dehaze, the target's per-channel dehaze ratio. The filter runs once.
    ImageRef secondTarget;
    LlfPlan plan;
    VkBuffer debugGain = VK_NULL_HANDLE;  // optional: width x height floats, the gain
    const DehazeView* dehaze = nullptr;   // same as analysed: the target receives dehaze x gain
    std::uint32_t slot = 0;
    LlfPhaseHook hook;
};

class LocalLaplacianProcessor final {
   public:
    static constexpr std::uint32_t kMaxSlots = 4;
    LocalLaplacianProcessor(const rawr::vk::GpuContext& gpu, const LlfConfig& config = {}, std::uint32_t slots = 1);
    ~LocalLaplacianProcessor();
    LocalLaplacianProcessor(const LocalLaplacianProcessor&) = delete;
    LocalLaplacianProcessor& operator=(const LocalLaplacianProcessor&) = delete;

    // Log luminance, its Gaussian pyramid and the statistics read back by
    // readStats(). (Re)allocates the slot when the size changes; the caller
    // only reuses a slot once its previous command buffer has completed.
    bool recordAnalyse(const LlfAnalyseInfo& info);
    // Host side, after the analyse submission completed.
    LlfStats readStats(std::uint32_t slot = 0) const;
    // The filter and the in-place gain; ends with a compute write ->
    // compute/transfer read barrier on the target(s). False = nothing recorded.
    bool recordApply(const LlfApplyInfo& info);

    std::uint64_t deviceBytes(std::uint32_t slot = 0) const;  // scratch held by the slot
    // Frees every slot's scratch (pipelines stay); the next analyse reallocates. No work may be in flight.
    void releaseScratch();

   private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace rawr::local_tone
