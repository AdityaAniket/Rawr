#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "color/RawrAutoExposure.h"

// Exposures of a bracketed Rexture capture (the Bracket setting): shorter frames in steps for the highlights and one
// longer step for the shadows, around the exposure the normal burst was taken at. Sensitivities are in the request
// coordinate (what goes on a capture request).
namespace rawrcam::capture::multiframe {

// The short steps reach the DNG's headroom (2 and 4 EV down) and one guard step goes below it: where a highlight clips
// in every short frame, the colours mix the steps' clip levels and green falls short of white, so it turns purple.
// The guard keeps that mix above the headroom; one frame of it is enough for that.
// Three per step also covers a lamp caught dark: kLadderShortFrameSpacingNs puts each at another point of the
// mains pulse. The guard's single frame has no such cover.
inline constexpr std::size_t kLadderFramesPerShortStep = 5u;
inline constexpr std::size_t kLadderGuardFrames = 2u;
// A deepest step at least this many times darker than the reference does the guard's job (nominally 64).
inline constexpr double kLadderGuardGain = 48.0;
inline constexpr std::size_t kLadderFramesPerLongStep = 5u;
inline constexpr std::size_t kMaxLadderFrames = 17u;  // two short steps of three, the guard and the long pair
// Frame duration of a short frame, so the next one starts this much later. A lamp can be fully off for part of each
// pulse, and copies must not all land there. This is 3 2/3 pulses at 100 Hz and 4.4 at 120 Hz: thirds, and fifths two
// apart, without having to know the mains frequency. (A 30 fps interval is four whole 120 Hz pulses.)
inline constexpr std::int64_t kLadderShortFrameSpacingNs = 36'666'667;
inline constexpr std::int64_t kLadderLongShutterMaxNs = 66'666'667;  // 1/15 s, the handheld cap of the long frames
inline constexpr double kLadderLongEv = 3.0;
inline constexpr double kLadderMinStepEv = 0.5;  // closer steps add nothing

struct LadderLimits {
    std::int64_t shutterMinNs = 0, shutterMaxNs = 0;
    std::int32_t isoMin = 0, isoMax = 0;
    std::int64_t flickerPeriodNs = 0;  // 0: no snapping
};

struct LadderFrame {
    std::int64_t exposureTimeNs = 0;
    std::int32_t sensitivity = 0;
    double ev = 0.0;  // shutter x ISO relative to the reference
};

// The frames to request, in capture order: 2, 4 and 6 (the guard) EV down, as far as the fastest shutter allows, then
// the long step, each step's frames together. Short steps come first so they sit closest to the press. A short step
// lowers ISO to base before it shortens the shutter. Steps that land within kLadderMinStepEv of the one before are
// dropped. A short step gets kLadderFramesPerShortStep frames, the guard kLadderGuardFrames, the long one
// kLadderFramesPerLongStep. Without room, the frames per step are cut back evenly, and the last steps go when even one
// each does not fit.
inline std::vector<LadderFrame> planLadder(std::int64_t refShutterNs, std::int32_t refIso, const LadderLimits& l,
                                           std::size_t maxFrames) {
    std::vector<LadderFrame> steps;
    if (refShutterNs <= 0 || refIso <= 0 || l.isoMin <= 0 || l.isoMax < l.isoMin || l.shutterMinNs <= 0 ||
        l.shutterMaxNs < l.shutterMinNs)
        return {};
    const double reference = double(refShutterNs) * double(refIso);
    const auto evOf = [&](std::int64_t shutter, std::int32_t iso) {
        return std::log2(double(shutter) * double(iso) / reference);
    };
    double lowestEv = 0.0;
    const auto addShort = [&](std::int64_t shutter, std::int32_t iso) {
        const double ev = evOf(shutter, iso);
        if (ev > lowestEv - kLadderMinStepEv) return;
        steps.push_back({shutter, iso, ev});
        lowestEv = ev;
    };
    for (const double down : {2.0, 4.0, 6.0}) {
        const double product = reference * std::exp2(-down);
        auto iso = static_cast<std::int32_t>(
            std::clamp<double>(std::round(double(refIso) * std::exp2(-down)), l.isoMin, l.isoMax));
        auto shutter = std::clamp<std::int64_t>(std::llround(product / iso), l.shutterMinNs, l.shutterMaxNs);
        // Mains flicker: a whole number of periods where the shutter is long enough, ISO making up the difference.
        if (l.flickerPeriodNs > 0 && shutter >= l.flickerPeriodNs) {
            shutter = color::rawr_ae::snapToFlicker(double(shutter), l.flickerPeriodNs, l.shutterMinNs,
                                                    l.shutterMaxNs);
            iso = static_cast<std::int32_t>(std::clamp<double>(std::round(product / double(shutter)), l.isoMin, l.isoMax));
        }
        addShort(shutter, iso);
    }

    const auto longMax = std::max(l.shutterMinNs, std::min(kLadderLongShutterMaxNs, l.shutterMaxNs));
    const auto longShutter = color::rawr_ae::snapToFlicker(
        std::min(double(longMax), double(refShutterNs) * std::exp2(kLadderLongEv)), l.flickerPeriodNs,
        l.shutterMinNs, longMax);
    const auto longIso = std::clamp(refIso, l.isoMin, l.isoMax);
    if (const double ev = evOf(longShutter, longIso); ev >= kLadderMinStepEv)
        steps.push_back({longShutter, longIso, ev});

    const std::size_t budget = std::min(maxFrames, kMaxLadderFrames);
    const auto copiesOf = [&](std::size_t step, std::size_t cap) {
        if (steps[step].ev >= 0.0) return std::min(cap, kLadderFramesPerLongStep);
        return std::min(cap, step < 2u ? kLadderFramesPerShortStep : kLadderGuardFrames);
    };
    const auto total = [&](std::size_t cap) {
        std::size_t count = 0;
        for (std::size_t step = 0; step < steps.size(); ++step) count += copiesOf(step, cap);
        return count;
    };
    std::size_t cap = kLadderFramesPerShortStep;
    while (cap > 1u && total(cap) > budget) --cap;
    if (steps.size() > budget) steps.resize(budget);
    std::vector<LadderFrame> frames;
    frames.reserve(total(cap));
    for (std::size_t step = 0; step < steps.size(); ++step)
        for (std::size_t i = 0; i < copiesOf(step, cap); ++i) frames.push_back(steps[step]);
    return frames;
}

// Stops of headroom a bracketed merged DNG can keep above the normal frames' white.
inline constexpr int kLadderDngStops = 4;

// The DNG keeps headroom by storing the data that far down and raising BaselineExposure. Lightroom mobile breaks up
// dark areas when the total lift (the scene's own BaselineExposure + the headroom) grows too large: a night scene at
// +2.9 EV was clean with 2 stops of headroom and patchy with 3 (16-bit integer and float alike). So very dark scenes
// keep less headroom in the DNG; what exceeds it clips there. The rendered JPEG keeps the full headroom.
inline constexpr float kLadderDngTotalLiftStops = 5.2f;
inline constexpr int kLadderDngMinStops = 2;
inline float ladderDngHeadroom(float headroom, float sceneLiftEv) noexcept {
    const int stops = std::clamp(static_cast<int>(std::floor(kLadderDngTotalLiftStops - sceneLiftEv)),
                                 kLadderDngMinStops, kLadderDngStops);
    return std::min(headroom, static_cast<float>(1 << stops));
}

// A received frame as the step rule sees it: what was requested, and how many times less light it got than the
// reference frame (0: unknown).
struct LadderReceived {
    std::int64_t requestedExposureNs = 0;
    std::int32_t requestedSensitivity = 0;
    double gain = 0.0;
};

struct LadderShorts {
    std::vector<std::size_t> frames;  // indices into the received frames, from the longest exposure to the shortest
    double headroom = 1.0;            // the output is clipped to white at this multiple of the normal white
};

// The short frames to merge. A step counts when at least one of its frames arrived at least 1.5x darker than the
// reference. At the first planned step with none, that step and every darker one are left out: highlights are then
// recovered up to what the last good step could measure and are white above it, instead of being filled from a
// shorter step across the gap. If that leaves no guard (kLadderGuardGain), white comes one step earlier still, where
// every clipped highlight reached.
inline LadderShorts selectLadderShorts(const std::vector<LadderFrame>& plan, const std::vector<LadderReceived>& got) {
    LadderShorts out;
    double deepest = 0.0, before = 0.0;  // gain of the last good step and of the one before
    for (std::size_t s = 0; s < plan.size(); ++s) {
        const auto& step = plan[s];
        if (step.ev >= 0.0) continue;
        if (s > 0 && step.exposureTimeNs == plan[s - 1].exposureTimeNs && step.sensitivity == plan[s - 1].sensitivity)
            continue;  // another copy of the same step
        double gain = 0.0;
        for (std::size_t i = 0; i < got.size(); ++i) {
            const auto& f = got[i];
            if (f.requestedExposureNs != step.exposureTimeNs || f.requestedSensitivity != step.sensitivity ||
                !(f.gain > 1.5))
                continue;
            out.frames.push_back(i);
            gain = gain > 0.0 ? std::min(gain, f.gain) : f.gain;
        }
        if (!(gain > 0.0)) {
            if (before > 0.0 && deepest < kLadderGuardGain)
                out.headroom = std::min(0.97 * before, double(1u << kLadderDngStops));
            break;
        }
        before = deepest;
        deepest = gain;
        // Just under the step's own clip point, so what clipped there lands on white.
        out.headroom = std::min(0.97 * gain, double(1u << kLadderDngStops));
    }
    return out;
}

}  // namespace rawrcam::capture::multiframe
