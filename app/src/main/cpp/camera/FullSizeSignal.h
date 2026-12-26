#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace rawrcam::camera {

// Rawr 17U fork (Dec 25): the 17 Ultra's 1x 50MP Q records more signal than the 12 MP viewfinder it is metered on, at
// the same ISO and shutter: ten photos at ISO 50, +0.22 to +0.49 EV by the green mean, median +0.40, while eighteen
// 12 MP photos match their viewfinder within 0.02. The photo came out lighter and clipped that much sooner. Its stills
// take a shutter shorter by this much, and the render counts it back (fullSizeMatchedLogExposure).
// The lens is the one CameraContextMetadata::photoPlacement marks.
constexpr double kFullSizeSignalEv = 0.4;
// Measured at the sensor's base ISO only; above it the still keeps the viewfinder's exposure.
constexpr int32_t kFullSizeSignalMaxIso = 50;
// A shutter this long can be holding a whole mains flicker period (1/120 s at the shortest): left alone.
constexpr int64_t kFullSizeSignalMaxShutterNs = 8'000'000;

// shutterIsOurs: neither Manual nor Shutter Priority, where the shutter is the user's own.
inline int64_t fullSizeStillShutterNs(int64_t shutterNs, int32_t iso, bool moreSignal, bool shutterIsOurs,
                                      int64_t minShutterNs) {
    if (!moreSignal || !shutterIsOurs || shutterNs <= 0 || iso <= 0 || iso > kFullSizeSignalMaxIso ||
        shutterNs >= kFullSizeSignalMaxShutterNs) return shutterNs;
    const auto shorter = int64_t(std::llround(double(shutterNs) * std::exp2(-kFullSizeSignalEv)));
    return std::min(shutterNs, std::max(shorter, std::max<int64_t>(1, minShutterNs)));
}

// The exposure a still counts as when it is matched to the viewfinder's request: a still shortened above stands for
// the request it came from. Every other still keeps its own.
inline double fullSizeMatchedLogExposure(double logExposure, double requestedLogExposure, bool moreSignal) {
    constexpr double kMatchEv = 0.15;
    if (!moreSignal || std::abs(logExposure - requestedLogExposure) < kMatchEv) return logExposure;
    // Shortened in part too, where the mode's shortest shutter stopped it (64 us metered: 54, not 48).
    const double under = requestedLogExposure - logExposure;
    return under > 0.0 && under < kFullSizeSignalEv + kMatchEv ? logExposure + kFullSizeSignalEv : logExposure;
}

// How far from the viewfinder's request a still may be and still be shown as it: one shortened in part is up to 0.25 over.
inline double fullSizeMatchTolerance(bool moreSignal) { return moreSignal ? 0.3 : 0.15; }

// The shortest shutter the full-size mode ran on Dec 25 was 54 us (asked for 38, metered at 51, the sun in the frame):
// the still could not be shortened, so its stronger signal comes off its gain instead. matched: a still found to be at
// the viewfinder's request, as fullSizeMatchedLogExposure returned it.
constexpr double kFullSizeShortestShutterNs = 60'000.0;
inline double fullSizeShownLogExposure(double matched, double logExposure, double shutterNs, double iso, bool moreSignal) {
    const bool unshortened = matched == logExposure;
    return moreSignal && unshortened && shutterNs < kFullSizeShortestShutterNs && iso <= kFullSizeSignalMaxIso + 1.0
               ? logExposure + kFullSizeSignalEv : matched;
}
}  // namespace rawrcam::camera
