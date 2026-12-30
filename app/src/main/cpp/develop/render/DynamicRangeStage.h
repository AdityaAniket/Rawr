#pragma once
#include <vulkan/vulkan.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "local_tone/Dehaze.h"
#include "local_tone/LocalLaplacian.h"
#include "rawr/vk/GpuContext.h"
#include "tonemap/LookSpec.h"

namespace rawrcam::develop::rendered {

// The look engine's Dynamic Range stage (after exposure, before the colour grade): dehaze, then the local
// Laplacian, applied in place to the scene-linear images before the tone curve. The library owns the maths; this
// orchestrates it for the viewfinder and video (one command buffer per frame, the plan from the slot's previous
// frame) and stills (two submissions, the plan from the image itself).
//
// The images at that point, in every path, are white-balanced camera RGB with sensor white at 1: raw_preview
// (viewfinder) and post-demosaic (stills, video) multiply by the white balance gains, the DCP stage edits in place
// and returns to the same basis, and the render gain (AE post-gain x render exposure) is applied later, in the
// tonemap shader. So:
// - luminance = AP1 Y row x camera->AP1 x render gain (dynamicRangeLuma);
// - dehaze runs on the stored values (already white balanced, darktable's input), DehazeParams::exposure = 1.

// One resolution for viewfinder, video and stills: the filter on Gaussian level 2 (1/4 per axis) and the
// guided upsample, so the viewfinder matches the photo.
// halfPyramid: the remapped pyramid in fp16 (stills) or fp32 (viewfinder, video).
rawr::local_tone::LlfConfig dynamicRangeConfig(bool halfPyramid = true) noexcept;
// Rawr 17U fork: stills keep the fp16 pyramid except on Adreno GPUs before the 800 series, where it is not trusted: Ed's
// #241 found it corrupting the viewfinder and video on Adreno 750 (white areas, black holes), and two Galaxy S24 Ultra
// photos with Local tone on (Dec 24, Telegram; the same GPU) came out that way.
bool stillHalfPyramid(std::uint32_t vendorId, const char* deviceName) noexcept;
rawr::local_tone::LlfParams llfParams(const tonemap_integration::LookDynamicRange& dr) noexcept;
rawr::local_tone::DehazeParams dehazeParams(const tonemap_integration::LookDynamicRange& dr) noexcept;
// Stored camera RGB -> the luminance the filter works on (AP1 Y, as rendered).
std::array<float, 3> dynamicRangeLuma(const std::array<float, 9>& cameraToAp1ColumnMajor, float renderGain) noexcept;

struct DynamicRangeTargets {
    std::uint32_t width = 0, height = 0;
    rawr::local_tone::ImageRef first;   // measured and receives the result (the scene-linear / HDR image)
    rawr::local_tone::ImageRef second;  // optional distinct copy (the SDR display copy): same gain / transmission
    rawr::local_tone::LlfKeep keep;     // Rawr 17U fork: the picture inside the images, without the sensor's blank edges
    rawr::local_tone::LlfStats seed;    // Rawr 17U fork: used while the slot has none of its own (a recording's first frames)
};

struct DynamicRangeRecord {
    bool dehaze = false;    // applied (fused into the filter or standalone)
    bool dehazeReused = false;  // ... with the previous frame's estimate
    bool analysed = false;  // local Laplacian statistics recorded
    bool applied = false;   // local Laplacian gain applied
    bool identity = false;  // the plan's gain is 1 (scene within the level's range): the filter's apply was skipped
    rawr::local_tone::LlfStats stats;  // the statistics the applied plan came from
    rawr::local_tone::LlfPlan plan;
};

// Rawr 17U fork: the scene's base range (LlfStats::baseRange, stops) as the viewfinder last measured it, for the exposure
// meter's look adjustments; 0 = not known (Local tone off, no frame yet).
inline std::atomic<float> viewfinderBaseRange{0.0f};
// Rawr 17U fork: what the scene takes off the look's Local tone Highlights in Video (slider units); 0 in Photo.
inline std::atomic<float> videoHighlightsCut{0.0f};
// Rawr 17U fork: the viewfinder's last statistics, for a recording's first frames: each slot applies its previous frame's
// plan, so the first three came out without Local tone. Invalid while Local tone is off.
class ViewfinderToneStats final {
   public:
    void store(const rawr::local_tone::LlfStats& stats) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        stats_ = stats;
    }
    rawr::local_tone::LlfStats load() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return stats_;
    }

   private:
    mutable std::mutex mutex_;
    rawr::local_tone::LlfStats stats_{};
};
inline ViewfinderToneStats viewfinderToneStats;

class DynamicRangeStage final {
   public:
    using Diagnostic = std::function<void(const std::string&)>;
    // slots: frames in flight (each slot is reused only after its previous command buffer completed).
    // Processors are created on first use.
    // halfPyramid: fp16 remapped pyramid (stills). The realtime users pass false: fp16 corrupts the live picture on
    // Adreno 750 (white areas, black holes, posterised edges, black frames) while fp32 is clean.
    // reuseDehaze: recordRealtime makes the dehaze estimate on every other frame only and recovers the frame between
    // with its predecessor's (viewfinder; the haze map then trails by one frame).
    DynamicRangeStage(const rawr::vk::GpuContext& gpu, std::uint32_t slots, Diagnostic diagnostic = {},
                      bool halfPyramid = true, bool reuseDehaze = false);
    ~DynamicRangeStage();
    DynamicRangeStage(const DynamicRangeStage&) = delete;
    DynamicRangeStage& operator=(const DynamicRangeStage&) = delete;

    // Viewfinder / video. Call after the slot's fence: reads the statistics of the slot's previous frame, records
    // the dehaze estimate and the analysis of this frame, and applies with the previous frame's plan (none on the
    // slot's first frame, or after a size change: then only dehaze applies). The statistics are smoothed over
    // time (LlfStatsFilter) so the plan does not flicker with sensor noise and hand motion; stills use the exact
    // plan. Dehaze is not smoothed: its airlight and t_min wobble moves the picture by < 0.002 EV.
    DynamicRangeRecord recordRealtime(VkCommandBuffer cmd, std::uint32_t slot, const DynamicRangeTargets& targets,
                                      const std::array<float, 3>& luma, const tonemap_integration::LookDynamicRange& dr);
    // Rawr 17U fork: builds the processors now (any thread, before the first record), not on the first frame.
    void prewarm() { (void)ensure(); }
    // A frame recorded without the stage: the slot's next frame has no plan.
    void skip(std::uint32_t slot) noexcept;

    // Stills: analysis, submit (returns the command buffer to continue in, after the GPU finished), plan, apply.
    DynamicRangeRecord recordStill(VkCommandBuffer cmd, const std::function<VkCommandBuffer()>& submitAndRestart,
                                   const DynamicRangeTargets& targets, const std::array<float, 3>& luma,
                                   const tonemap_integration::LookDynamicRange& dr);

    std::uint64_t deviceBytes() const;
    // Frees the scratch (pipelines stay). No work may be in flight.
    void releaseScratch() noexcept;
    VkDevice device() const noexcept { return gpu_.device; }

   private:
    bool ensure();
    static void barrier(VkCommandBuffer cmd);
    struct SlotState {
        std::uint32_t width = 0, height = 0;
        bool analysed = false;
    };
    rawr::vk::GpuContext gpu_;
    bool halfPyramid_;
    bool reuseDehaze_;
    struct {  // the last frame's estimate, if it may serve the next frame
        bool valid = false;
        std::uint32_t slot = 0, width = 0, height = 0;
        float strength = 0.0f, distance = 0.0f;
        std::chrono::steady_clock::time_point at{};
    } haze_;
    std::uint32_t slotCount_;
    Diagnostic diagnostic_;
    std::unique_ptr<rawr::local_tone::LocalLaplacianProcessor> llf_;
    std::unique_ptr<rawr::local_tone::DehazeProcessor> dehaze_;
    bool unavailable_ = false;
    std::vector<SlotState> slots_;
    rawr::local_tone::LlfStatsFilter filter_;  // realtime plan statistics, shared by the slots (frame order)
    std::chrono::steady_clock::time_point lastPlan_{};
};

}  // namespace rawrcam::develop::rendered
