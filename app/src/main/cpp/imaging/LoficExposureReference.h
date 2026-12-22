#pragma once

#include <algorithm>
#include <cmath>

#include "color/RawrAutoExposure.h"

namespace rawrcam::imaging::lofic_ae {

// Maximum highlight roll-off above display white that Matrix lets LOFIC + tone mapping absorb
// before gently darkening the displayed key (analogous to HDR+ headroom, without distorting
// sensor underexposure or reachable-exposure clamping).
inline constexpr float kLoficMatrixDisplayHeadroomEv = 2.5f;

// Undo the merged LOFIC viewfinder normalization (white = meterScale * LongWhite) in FrameObservation.
// Shifting both logExposure and shutterNs by meterScale keeps keyScene, linearMean, readHighlight,
// and sceneEv100 (Night Look) exact across the entire unclipped Long+Short range.
inline float applyMergedMeterScale(color::rawr_ae::FrameObservation& f, float meterScale) noexcept {
    if (!std::isfinite(meterScale) || !(meterScale > 1.0f)) return 0.0f;
    const double scale = double(meterScale);
    const double scaleEv = std::log2(scale);
    f.logExposure -= scaleEv;
    f.shutterNs /= scale;
    return float(scaleEv);
}

// Adapt Rawr AE metering policy and headroom for a merged 1x LOFIC photo frame without modifying
// shared RawrAutoExposure.h:
//  - Physical headroom already lives in Short, so Rawr AE does not add artificial sensor headroomEv.
//  - Matrix absorbs up to kLoficMatrixDisplayHeadroomEv of merged highlights before guarding display key.
//  - Centre-Weighted and Average keep their unclipped linear mean over the full merged range.
//  - Highlight keeps its exact upstream 0.80 display-white placement without Long-clip blindness.
inline void adjustLoficMeterPolicy(color::rawr_ae::MeterPolicy& policy, color::rawr_ae::Settings& settings,
                                   float scaleEv, bool loficPhoto) noexcept {
    if (!loficPhoto || !(scaleEv > 0.0f)) return;
    settings.headroomEv = 0.0f;
    if (!policy.highlightPriority && !policy.linearMean) {
        const float displayHeadroomEv = std::min(kLoficMatrixDisplayHeadroomEv, scaleEv);
        policy.channelMarginEv -= displayHeadroomEv;
        policy.lumaMarginEv -= displayHeadroomEv;
    }
}

// Rebuild the ordinary shutter from the scene key, Night Look and user EV.
// Neither the Highlight guard nor the Short-driven request belongs in this
// reference. Otherwise each clipped frame could lower the next frame's floor.
inline int64_t normalShutter(const color::rawr_ae::Metered& metered, const color::rawr_ae::Settings& settings,
                             color::rawr_ae::ExposureFilter& filter, uint64_t timestampNs,
                             const color::rawr_ae::FilterPolicy& policy) noexcept {
    namespace ae = color::rawr_ae;
    const double key = metered.desiredLogExposure - double(metered.guardEv);
    ae::SolveRequest request;
    request.exposure = std::exp2(filter.update(key, timestampNs, policy));
    request.mode = settings.mode;
    request.balanceEv = settings.balanceEv;
    request.lockedShutterNs = settings.lockedShutterNs;
    request.lockedIso = settings.lockedIso;
    request.flickerPeriodNs = settings.flickerPeriodNs;
    request.limits = settings.limits;
    return ae::solve(request).shutterNs;
}

}  // namespace rawrcam::imaging::lofic_ae
