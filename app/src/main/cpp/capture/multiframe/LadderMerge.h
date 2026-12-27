#pragma once

#include <cstdint>
#include <cstdlib>
#include <optional>
#include <vector>

#include "capture/multiframe/FrozenBurst.h"
#include "capture/multiframe/LadderPlan.h"
#include "capture/multiframe/MergeExposure.h"

// The frame list of a bracketed Rexture merge: the normal burst, then the ladder's long frames, then its short ones
// from the longest to the shortest.
namespace rawrcam::capture::multiframe {

struct LadderMergeFrames {
    std::vector<rawr::raw_gpu_pipeline::BurstFrame> frames;
    std::optional<std::uint32_t> firstLong;
    std::optional<std::uint32_t> firstShort;  // unset: long frames only
    float headroom = 1.0f;
    std::vector<LadderFrames::Use> used;  // per bracket frame
};

// burst.frames carry their linear exposure (seconds x ISO, the merge's unit). Long and short frames are judged
// separately; nullopt where neither is usable and the burst merges as an ordinary one.
inline std::optional<LadderMergeFrames> ladderMergeFrames(const FrozenBurst& burst) {
    if (!burst.ladder || burst.referenceIndex >= burst.frames.size() || burst.metadata.size() != burst.frames.size() ||
        burst.ladder->metadata.size() != burst.ladder->frames.size())
        return std::nullopt;
    auto metadata = burst.metadata;
    metadata.insert(metadata.end(), burst.ladder->metadata.begin(), burst.ladder->metadata.end());
    const auto exposures = ladderExposures(metadata);
    const std::size_t normal = burst.frames.size();
    const float reference = burst.frames[burst.referenceIndex].exposure;
    const auto referenceIso = burst.metadata[burst.referenceIndex].sensitivity;
    LadderMergeFrames out;
    out.frames = burst.frames;
    out.used.assign(burst.ladder->frames.size(), LadderFrames::Use::Unused);
    // Long frames were asked for at the base's ISO; the report can differ by a step.
    for (std::size_t i = 0; i < burst.ladder->frames.size(); ++i) {
        const auto& m = burst.ladder->metadata[i];
        const float exposure = float(linearExposure(m) * 1.0e-6);
        if (std::abs(m.sensitivity - referenceIso) * 100 > 3 * referenceIso ||
            exposure < reference * kRextureLongFrameMinRatio)
            continue;
        if (!out.firstLong) out.firstLong = static_cast<std::uint32_t>(out.frames.size());
        out.frames.push_back(burst.ladder->frames[i]);
        out.frames.back().exposure = exposure;
        out.used[i] = LadderFrames::Use::Long;
    }
    std::vector<LadderReceived> received;
    for (std::size_t i = 0; i < burst.ladder->frames.size(); ++i) {
        const auto& m = burst.ladder->metadata[i];
        const double exposure = exposures[normal + i] * 1.0e-6;
        received.push_back({m.requestedExposureTimeNs.value_or(0), m.requestedSensitivity.value_or(0),
                            exposure > 0.0 ? double(reference) / exposure : 0.0});
    }
    const auto shorts = selectLadderShorts(burst.ladder->plan, received);
    if (!shorts.frames.empty()) {
        out.firstShort = static_cast<std::uint32_t>(out.frames.size());
        out.headroom = float(shorts.headroom);
        for (const std::size_t i : shorts.frames) {
            out.used[i] = LadderFrames::Use::Short;
            out.frames.push_back(burst.ladder->frames[i]);
            out.frames.back().exposure = float(exposures[normal + i] * 1.0e-6);
        }
    }
    if (!out.firstLong && !out.firstShort) return std::nullopt;
    return out;
}

}  // namespace rawrcam::capture::multiframe
