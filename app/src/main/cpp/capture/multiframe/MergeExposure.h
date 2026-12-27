#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

#include "metadata/FrameMetadataSnapshot.h"

// Exposure bookkeeping shared by the merges: the linear exposure of a frame and the merged noise scale. Only ratios
// between exposures of one capture are used, so the unit is arbitrary.
namespace rawrcam::capture::multiframe {

inline constexpr std::uint32_t kMergeAlgorithmHdrPlusQuality = 2u;
// HDR+ Bracketed: HDR+ Quality on a burst metered darker for highlight headroom (see BracketExposure.h).
inline constexpr std::uint32_t kMergeAlgorithmHdrPlusBracketed = 3u;
// Rawr 17U fork: LONG mode (long exposure), from apos-fandango's rawr-xiaomi14u (Motion, Dec 10-12): his CPU stacker
// (native/astro_stack) combines the frames, read from the journal. Average = SMOOTH (one long exposure, tripod),
// Lighten = LIGHT TRAILS (brightest moment where something passed), Aligned = SMOOTH handheld (daylight's short
// viewfinder frames, each aligned to the middle one and averaged; frames that don't line up are left out).
// Astro = NIGHT's ASTRO (Dec 25): his Night / Astro stack, the sky aligned on the stars and the ground fixed.
inline constexpr std::uint32_t kMergeAlgorithmAstro = 8u;
inline constexpr std::uint32_t kMergeAlgorithmMotionAverage = 9u;
inline constexpr std::uint32_t kMergeAlgorithmMotionLighten = 10u;
inline constexpr std::uint32_t kMergeAlgorithmMotionAligned = 11u;
// Merges done by native/astro_stack from the journal (never live, no GPU merge).
inline constexpr bool isStackerMerge(std::uint32_t a) noexcept {
    return a == kMergeAlgorithmAstro || a == kMergeAlgorithmMotionAverage || a == kMergeAlgorithmMotionLighten || a == kMergeAlgorithmMotionAligned;
}
// Rexture (native/multiframe/merge_rexture): equal-exposure bursts at native resolution. One merge window holds up
// to kRextureMaxPixels (~72 bytes of arena per pixel: ~0.91 GiB at 13 MP, ~3.45 GiB at 50 MP on the device, between
// HDR+ Quality). Larger frames merge in strips of that size (MfsrCaptureJob, DNG only), like the other
// merges; keep this equal to the strip budget there.
inline constexpr std::uint32_t kMergeAlgorithmRexture = 4u;
inline constexpr std::uint64_t kRextureMaxPixels = 56'000'000ull;
inline constexpr double kRextureLongFrameMinRatio = 1.4142135623730951;  // +0.5 EV
// Linear RAW exposure of one delivered frame: exposure time x sensor gain
// (the post-RAW boost is applied after RAW, so it is not part of the signal).
// Reported (CaptureResult) values, falling back to the request copy; 0 when
// neither is known.
inline double linearExposure(const metadata::FrameMetadataSnapshot& m) noexcept {
    const std::int64_t time = m.exposureTimeNs > 0 ? m.exposureTimeNs : m.requestedExposureTimeNs.value_or(0);
    const std::int32_t iso = m.sensitivity > 0 ? m.sensitivity : m.requestedSensitivity.value_or(0);
    if (time <= 0 || iso <= 0) return 0.0;
    return double(time) * double(iso);
}

// linearExposure of every frame of a ladder burst. The reported ISO of a very short exposure can be off (a request the
// pixels show delivered as 400 reported as 438, 800 or 378), so a frame requested at a low ISO, which no sensor mode
// caps, is taken from its request, converted to the report's ISO coordinate. That coordinate's scale (1, 8, ... by
// sensor) is report / request of the low request with the longest shutter, where the reports are sound. Higher requests
// can be capped: their report stands.
template <class Frames>
std::vector<double> ladderExposures(const Frames& frames) {
    std::int32_t lowest = 0;
    for (const auto& m : frames) {
        const std::int32_t asked = m.requestedSensitivity.value_or(0);
        if (asked > 0 && (lowest == 0 || asked < lowest)) lowest = asked;
    }
    const std::int32_t lowIso = 4 * lowest;
    double scale = 0.0;
    std::int64_t longest = 0;
    for (const auto& m : frames) {
        const std::int32_t asked = m.requestedSensitivity.value_or(0);
        if (asked <= 0 || asked > lowIso || m.sensitivity <= 0 || m.exposureTimeNs <= longest) continue;
        longest = m.exposureTimeNs;
        scale = double(m.sensitivity) / double(asked);
    }
    std::vector<double> exposures;
    exposures.reserve(frames.size());
    for (const auto& m : frames) {
        const std::int32_t asked = m.requestedSensitivity.value_or(0);
        const bool fromRequest = scale > 0.0 && asked > 0 && asked <= lowIso && m.exposureTimeNs > 0;
        exposures.push_back(fromRequest ? double(m.exposureTimeNs) * double(asked) * scale : linearExposure(m));
    }
    return exposures;
}

// Variance scale of an HDR+ Quality merge relative to its reference frame, for the
// merged DNG's NoiseProfile (variance = S*x + O in the reference's normalized
// units): {shot scale for S, read scale for O}. Frame i is scaled by
// 1/ef_i to the reference and weighted by ef_i (exposure-weighted mean), and
// its noise follows the reference profile at its own gain g_i (S ~ g, O ~ g^2):
//   shot = sum(ef_i g_i) / sum(ef_i)^2,  read = sum(g_i^2) / sum(ef_i)^2.
// A uniform burst of N frames gives {1/N, 1/N}. This is the static-scene
// ideal; rejected (moving) regions keep more noise.
// skipUnder (Rawr 17U fork, HDR+ Bracketed - Steve's v26): its under frames (more than 1/8 EV darker) are the highlight
// layer, not part of the merge. false for every other merge.
inline std::array<double, 2> mergedNoiseVarianceScale(const std::vector<metadata::FrameMetadataSnapshot>& metadata,
                                                      std::uint32_t referenceIndex, bool skipUnder = false) noexcept {
    if (referenceIndex >= metadata.size()) return {1.0, 1.0};
    const auto& refMeta = metadata[referenceIndex];
    const double ref = linearExposure(refMeta);
    const std::int32_t refIso = refMeta.sensitivity > 0 ? refMeta.sensitivity : refMeta.requestedSensitivity.value_or(0);
    if (ref <= 0.0 || refIso <= 0) return {1.0, 1.0};
    double sumEf = 0.0, sumShot = 0.0, sumRead = 0.0;
    for (const auto& m : metadata) {
        const double e = linearExposure(m);
        const std::int32_t iso = m.sensitivity > 0 ? m.sensitivity : m.requestedSensitivity.value_or(0);
        if (e <= 0.0 || iso <= 0) continue;
        const double ef = e / ref;
        if (skipUnder && ef < 0.917) continue;  // an under frame (the highlight layer) is not part of the merge
        const double g = double(iso) / double(refIso);
        sumEf += ef;
        sumShot += ef * g;
        sumRead += g * g;
    }
    if (!(sumEf > 0.0)) return {1.0, 1.0};
    const double norm = 1.0 / (sumEf * sumEf);
    return {std::min(1.0, sumShot * norm), std::min(1.0, sumRead * norm)};
}

}  // namespace rawrcam::capture::multiframe
