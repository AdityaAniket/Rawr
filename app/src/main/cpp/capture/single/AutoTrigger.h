#pragma once
// Rawr 17U fork: AUTO TRIGGER. Takes the photo when the scene changes: something moves into the frame (MOTION) or
// the whole frame flashes brighter (LIGHTNING). Each viewfinder RAW frame is read on the CPU as a coarse grid of
// cell means (16 x 12, a few dozen samples a cell); a cell's level is normalised by the frame's exposure
// (shutter x ISO), so the auto exposure moving does not count as a change. Each cell is compared with a slowly
// following background of itself. The app polls triggerCount() and fires the shutter when it rises.

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>

struct AImage;
struct AHardwareBuffer;

namespace rawrcam::capture {

class AutoTriggerDetector {
   public:
    static constexpr int kCols = 16;
    static constexpr int kRows = 12;
    static constexpr int kCells = kCols * kRows;
    using Grid = std::array<float, kCells>;  // mean RAW level above black, per cell

    enum class Mode : int { Off = 0, Motion = 1, Lightning = 2 };

    struct Result {
        bool fired = false;
        int changedCells = 0;     // cells past the motion threshold
        float maxCellEv = 0.0f;   // largest cell change (EV, either way)
        float frameEv = 0.0f;     // whole-frame change (EV, brighter > 0)
        int usableCells = 0;      // cells compared (not near black or clipping, not flickering)
        // The first changed cells (row * 16 + column), for the log: which part of the frame fired it.
        static constexpr int kListed = 8;
        int listed = 0;
        int cell[kListed]{};
        float cellEv[kListed]{};      // its change from the background
        float cellWander[kListed]{};  // its learnt slow wander
    };

    // sensitivity: 0 low, 1 medium, 2 high.
    void configure(Mode mode, int sensitivity) noexcept;
    void reset() noexcept;
    // levels: cell means above black; exposure: shutter ns x ISO of that frame; whiteAboveBlack: the RAW range.
    Result observe(const Grid& levels, double exposure, float whiteAboveBlack, std::uint64_t timestampNs) noexcept;

   private:
    Mode mode_ = Mode::Off;
    int sensitivity_ = 1;
    Grid background_{};
    Grid deviation_{};             // each cell's mean frame-to-frame wander (EV), learnt while nothing fires
    Grid wander_{};                // each cell's mean distance from its background (EV): leaves, clouds, kept
                                   // from arming on, through the re-learning after each shot
    Grid previous_{};              // last frame's cell levels (EV)
    std::array<bool, kCells> usable_{};  // neither near black nor near clipping in the background
    float frameBackground_ = 0.0f;
    int warmFrames_ = 0;
    int pending_ = 0;              // consecutive frames past the threshold
    bool havePrevious_ = false;
    std::uint64_t startNs_ = 0;    // the first frame seen after arming; nothing is watched for kStartDelayNs
    double lastExposure_ = 0.0;
    int stableFrames_ = 0;         // frames since the exposure last moved by more than 0.1 EV
    std::uint64_t holdUntilNs_ = 0;
};

class AutoTrigger {
   public:
    static AutoTrigger& instance();
    void arm(int mode, int sensitivity);
    void disarm();
    bool armed() const noexcept { return armed_.load(std::memory_order_relaxed); }
    std::uint32_t triggerCount() const noexcept { return count_.load(std::memory_order_relaxed); }
    // LIGHTNING: the timestamp of the frame that fired (0 = none), taken once by the next merged still, which builds on
    // that frame instead of the ring's middle one: the flash is only in the newest frames, and merged around an
    // earlier frame it was dropped as not matching (vlight2, Dec 19: four photos of the dark room). Older than 2 s:
    // dropped.
    std::uint64_t takeLightningAnchor(std::uint64_t newestFrameNs) noexcept;
    // One viewfinder RAW frame (called from the frame submit path while armed).
    void observeFrame(AImage* image, AHardwareBuffer* ahb, int acquireFenceFd, float black, float white,
                      std::int64_t exposureTimeNs, std::int32_t sensitivity, std::uint64_t timestampNs);

   private:
    std::atomic<bool> armed_{false};
    std::atomic<std::uint32_t> count_{0};
    std::atomic<int> mode_{0};
    std::atomic<std::uint64_t> lightningAnchorNs_{0};
    std::mutex mutex_;
    AutoTriggerDetector detector_;
    std::uint64_t lastStatsLogNs_ = 0;
};

// The coarse grid of one RAW frame (all four Bayer sites alike), or nullopt when the buffer cannot be read.
std::optional<AutoTriggerDetector::Grid> sampleAutoTriggerGrid(AImage* image, AHardwareBuffer* ahb, int acquireFenceFd,
                                                               float black);

}  // namespace rawrcam::capture
