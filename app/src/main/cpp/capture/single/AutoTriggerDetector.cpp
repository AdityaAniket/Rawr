#include "capture/single/AutoTrigger.h"

#include <algorithm>
#include <cmath>

// Rawr 17U fork: AUTO TRIGGER's detector, apart from the Android buffer code so the host tests can build it.
namespace rawrcam::capture {
namespace {

struct Thresholds {
    float cellEv;     // a cell this much brighter or darker than its background has changed
    int minCells;     // MOTION: this many changed cells fire
    float frameEv;    // LIGHTNING: the whole frame this much brighter fires
};

// Low / medium / high (to be tuned on the 17U). A cell is 1/192 of the frame.
constexpr Thresholds kThresholds[3] = {{0.70f, 6, 1.00f}, {0.45f, 3, 0.60f}, {0.30f, 2, 0.35f}};
constexpr int kWarmFrames = 16;          // frames that build the background before anything can fire
constexpr int kStableFrames = 8;         // frames of unchanged exposure before the background is built
constexpr float kBackgroundFollow = 0.08f;
constexpr float kGlobalShare = 0.50f;    // MOTION: half the frame changing at once is the light, not something moving
constexpr float kGlobalFrameEv = 0.30f;  // MOTION: the whole frame this much brighter or darker is the light too
constexpr float kFlickerEv = 0.25f;      // a cell changing this much a frame on average (a flickering LED, a TV) is out
constexpr std::uint64_t kHoldMotionNs = 3'000'000'000ull;
// After arming (the setting turned on, back to the viewfinder): the hand that did it and the phone settling on its support
// are not the scene (vauto4: a shot 2 s after coming back from Settings).
constexpr float kWanderFollow = 0.03f;    // how fast a cell's slow wander is learnt (about 1 s)
constexpr std::uint64_t kStartDelayNs = 3'000'000'000ull;
constexpr std::uint64_t kHoldLightningNs = 1'000'000'000ull;

float cellEv(float level, double exposure, float floor) {
    return float(std::log2(double(std::max(level, floor)) / std::max(exposure, 1.0)));
}

}  // namespace

void AutoTriggerDetector::configure(Mode mode, int sensitivity) noexcept {
    mode_ = mode;
    sensitivity_ = std::clamp(sensitivity, 0, 2);
    reset();
}

void AutoTriggerDetector::reset() noexcept {
    warmFrames_ = 0;
    havePrevious_ = false;
    startNs_ = 0;
    wander_ = Grid{};
    pending_ = 0;
    stableFrames_ = 0;
    lastExposure_ = 0.0;
    holdUntilNs_ = 0;
}

AutoTriggerDetector::Result AutoTriggerDetector::observe(const Grid& levels, double exposure, float whiteAboveBlack,
                                                         std::uint64_t timestampNs) noexcept {
    Result r;
    if (mode_ == Mode::Off || !(exposure > 0.0) || !(whiteAboveBlack > 0.0f)) return r;
    if (startNs_ == 0) startNs_ = timestampNs;
    if (timestampNs < startNs_ + kStartDelayNs) return r;
    // Below 0.3% of the range a cell is mostly read noise: it counts as that floor, so dark cells cannot fire.
    const float floor = whiteAboveBlack * 0.003f;
    const float clip = whiteAboveBlack * 0.85f;
    Grid ev{};
    double sum = 0.0;
    for (int i = 0; i < kCells; ++i) {
        ev[i] = cellEv(levels[i], exposure, floor);
        sum += std::clamp(levels[i], floor, clip);
    }
    const float frame = cellEv(float(sum / kCells), exposure, floor);
    // Each cell's change since the last frame: a flickering LED or a TV swings by an EV or more from frame to
    // frame, sensor noise by a few hundredths.
    Grid step{};
    for (int i = 0; i < kCells; ++i) step[i] = std::fabs(ev[i] - previous_[i]);
    const bool havePrevious = havePrevious_;
    previous_ = ev;
    havePrevious_ = true;
    // The auto exposure settling (after a shot, after a light change) moves the clipped and the near-black cells
    // differently from the rest: nothing is compared until the exposure has held still for a while.
    const bool exposureMoved = lastExposure_ > 0.0 && std::fabs(std::log2(exposure / lastExposure_)) > 0.1;
    lastExposure_ = exposure;
    stableFrames_ = exposureMoved ? 0 : stableFrames_ + 1;
    if (holdUntilNs_ != 0 && timestampNs < holdUntilNs_) return r;
    if (holdUntilNs_ != 0) {  // the hold after a shot is over: start the background again from what is there now
        holdUntilNs_ = 0;
        warmFrames_ = 0;
    }
    if (stableFrames_ < kStableFrames) {
        warmFrames_ = 0;
        pending_ = 0;
        return r;
    }
    if (warmFrames_ < kWarmFrames) {
        const float follow = warmFrames_ == 0 ? 1.0f : 0.25f;
        for (int i = 0; i < kCells; ++i) {
            // The mean frame-to-frame change while the background builds.
            if (warmFrames_ == 0) deviation_[i] = 0.0f;
            else if (havePrevious) deviation_[i] += (step[i] - deviation_[i]) / float(warmFrames_);
            background_[i] += follow * (ev[i] - background_[i]);
            const bool inRange = levels[i] > 2.0f * floor && levels[i] < clip;
            usable_[i] = (warmFrames_ == 0 ? true : usable_[i]) && inRange;
        }
        frameBackground_ += follow * (frame - frameBackground_);
        ++warmFrames_;
        return r;
    }
    const auto& t = kThresholds[sensitivity_];
    int usable = 0;
    for (int i = 0; i < kCells; ++i) {
        if (!usable_[i] || deviation_[i] > kFlickerEv) continue;
        ++usable;
        const float d = std::fabs(ev[i] - background_[i]);
        r.maxCellEv = std::max(r.maxCellEv, d);
        // Past the sensitivity's step and well past the cell's own wander: noise, a flickering screen (frame to
        // frame), leaves or clouds through a window (slowly, around the background).
        if (d >= std::max({t.cellEv, 4.0f * deviation_[i], 3.0f * wander_[i]})) {
            ++r.changedCells;
            if (r.listed < Result::kListed) {
                r.cell[r.listed] = i;
                r.cellEv[r.listed] = d;
                r.cellWander[r.listed] = wander_[i];
                ++r.listed;
            }
        }
    }
    r.frameEv = frame - frameBackground_;
    r.usableCells = usable;
    bool over = false;
    if (mode_ == Mode::Motion) {
        if (usable == 0 || r.changedCells >= int(kGlobalShare * usable) ||
            std::fabs(r.frameEv) >= kGlobalFrameEv) {  // the light changed (or nothing usable): start again
            warmFrames_ = 0;
            pending_ = 0;
            return r;
        }
        over = r.changedCells >= t.minCells;
    } else {
        over = r.frameEv >= t.frameEv;
    }
    // MOTION needs the change on two frames running (one odd frame does not fire); a lightning flash fires at once.
    pending_ = over ? pending_ + 1 : 0;
    r.fired = pending_ >= (mode_ == Mode::Motion ? 2 : 1);
    if (r.fired) {
        pending_ = 0;
        holdUntilNs_ = timestampNs + (mode_ == Mode::Motion ? kHoldMotionNs : kHoldLightningNs);
        return r;
    }
    if (!over) {
        for (int i = 0; i < kCells; ++i) {
            // The mean frame-to-frame change keeps following (a cell that starts flickering later is left out).
            deviation_[i] += kBackgroundFollow * (step[i] - deviation_[i]);
            if (usable_[i]) wander_[i] += kWanderFollow * (std::fabs(ev[i] - background_[i]) - wander_[i]);
            background_[i] += kBackgroundFollow * (ev[i] - background_[i]);
        }
        frameBackground_ += kBackgroundFollow * (frame - frameBackground_);
    }
    return r;
}

}  // namespace rawrcam::capture
