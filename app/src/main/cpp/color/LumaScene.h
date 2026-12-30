#pragma once

// Rawr 17U fork, the RAWR 17U LUMA look: what a scene does to it, from what the exposure meter read. Used by the camera
// (SessionFrameCallbacks.cpp, frame by frame) and by the Renderer (a DNG taken with another look, renderer/LumaMeter.h),
// so both give the same photo.

#include <algorithm>
#include <cmath>

#include "color/RawrAutoExposure.h"
#include "tonemap/LookSpec.h"

namespace rawrcam::color::luma17u {

namespace ae = rawrcam::color::rawr_ae;

// Rawr 17U fork, the RAWR 17U LUMA look (Paulo, Dec 23, beach photos): RAWR NTRL plus four daylight adjustments, for
// photos in Matrix without a spot, not on the LOFIC lens. Plain Rawr AE stays Ed's.
constexpr float k17uBrightLiftEv = 0.8f;      // MeterPolicy::brightLiftEv: the key, where the highlights have room
// Settings::extraHeadroomEv: the RAW keeps a bright sky; needs a burst. Every EV of it is an EV less light in the shade,
// so only the main camera's large sensor takes it: on the tele (17:20, sun on the sea) 1 EV of it made the shadows' noise
// 2.4 times RAWR NTRL's.
constexpr float k17uExtraHeadroomEv = 0.75f;
constexpr float k17uMainMaxAperture = 2.0f;  // the main is f/1.67; tele, ultra-wide and front are slower
// Added to the look's Local tone Shadows, with the blacks held where RAWR NTRL has them (LookSpec.h, withSceneShadows
// and withSceneBlacks). It was 45 without that: the blacks came up too, and the photos looked flat (Dec 24).
constexpr float k17uShadows = 25.0f;
// Paulo on the 17:27 pair (60 and half the guard, twice RAWR NTRL's median): a little less, so a quarter off both.
// Against the sun: part of the guard's darkening given back (MeterPolicy::guardRecoverShare); each EV of it takes 2 stops
// off the look's Range, which left the clouds as RAWR NTRL has them on three photos' DNGs (Dec 23).
constexpr float k17uGuardRecover = 0.4f;
constexpr float k17uRangeCutPerEv = 2.0f;
// At least this much in all, clouds or not, only shown and not captured where they leave no room; the look's Range gives
// the sky back. On five photos' DNGs against the sun (Dec 23-24) the median went 63 -> 95 and 40 -> 61, with the clouds as
// bright as RAWR NTRL's. Holding them with Local tone's Highlights turned them grey.
constexpr float k17uBrightFullEv = 0.7f;
// A bright view from the shade takes this much less (Paulo, Dec 25, two beach pairs with GCam: ours too light, GCam's a
// little dark). Worked out on the DNG of 10:53 against a curve halfway between the two: its median went 115 -> 101. The
// sunsets keep nearly all of the lift.
constexpr float k17uBrightViewLessEv = 0.2f;
constexpr float k17uBrightOverRangeCutPerEv = 3.6f;
// A cloudy scene (cloudySceneWeight) takes half of it all: the lift, the shadows, the view's cut and the deeper blue. A
// user and Paulo, Dec 26: flat, shadows without depth, blue too strong. On the beach DNG of 07:34 the median (lightness)
// went 49 -> 40 with RAWR NTRL at 35.
constexpr float k17uCloudyLessEv = 0.35f;
constexpr float k17uCloudyShare = 0.5f;
// Open sun, where the highlights leave room for all of brightLiftEv (Paulo and Egoist, Dec 25, against GCam: "crushed
// shadows" under a lounger, median 21 of 255 there and 36 in GCam): most of the blacks' cut goes, as it was made for the
// night, and the shadows come up a little more. By the share of that lift, so a view from the shade keeps its own.
constexpr float k17uOpenSunShadows = 15.0f;
constexpr float k17uOpenSunBlacksShare = 0.9f;
// A bright view from a deep shade (deepShadeWeight): half the blacks' cut and a little more shadow. On the DNG of 12:22 the
// median went 72 -> 81 and the darkest 5% 14 -> 20 of 255, the view as it was.
constexpr float k17uDeepShadeShadows = 10.0f;
constexpr float k17uDeepShadeBlacksShare = 0.5f;
constexpr float k17uShadowsTauSec = 0.4f;
// Dim scenes, from three RAWR NTRL photos' DNGs (Dec 23, 18:38: beach at dusk EV100 0.2, bedroom 4.1, garden under a
// bright sky -2): median 30 -> 47, 52 -> 73 and 35 -> 61, highlights as they were.
constexpr float k17uDimLiftEv = 0.8f;      // MeterPolicy::dimLiftEv
constexpr float k17uDimLiftFullEv = 0.6f;  // MeterPolicy::dimLiftFullEv
constexpr float k17uDimDarkScale = 0.6f;   // MeterPolicy::dimDarkScale: exposure and shadows, for a night that stays night
// Lamps and lit walls held down (Paulo, 19:16, a bedroom with its bathroom lit: "the lights blow out"): off the look's
// Range, per EV the highlights had no room for or 0.6 of the lift, and off its Highlights. The DNGs of 18:51 put the
// bright parts at 206 and 217 with it, under RAWR NTRL's 221 and 228.
constexpr float k17uDimRangeCutPerEv = 4.0f;
constexpr float k17uDimRangeLiftShare = 0.6f;
constexpr float k17uDimHighlights = 25.0f;
constexpr float k17uDimHighlightsFullEv = 0.35f;  // the lift at which all of it applies
constexpr float k17uPeakPercentile = 0.998f;  // MeterPolicy::peakPercentile
constexpr float k17uDimHeadroomEv = 0.75f;    // Settings::dimHeadroomEv; the main camera only, as k17uExtraHeadroomEv

// The meter with the look's lifts. full: with a burst behind it (all of them); else only the room lift.
inline void applyPolicy(ae::MeterPolicy& p, bool full, float baseRange) noexcept {
    p.brightLiftEv = k17uBrightLiftEv;
    if (!full) return;
    p.guardRecoverShare = k17uGuardRecover;
    p.brightFullEv = k17uBrightFullEv;
    p.brightViewLessEv = k17uBrightViewLessEv;
    p.brightCloudyLessEv = k17uCloudyLessEv;
    p.viewBaseRange = baseRange;
    p.dimLiftEv = k17uDimLiftEv;
    p.dimLiftFullEv = k17uDimLiftFullEv;
    p.dimDarkScale = k17uDimDarkScale;
    p.peakPercentile = k17uPeakPercentile;
}

struct SceneTone {
    float liftEv = 0.0f;         // exposure over RAWR NTRL's
    float shadows = 0.0f;        // Local tone, slider units
    float rangeCut = 0.0f;       // stops
    float highlightsCut = 0.0f;  // slider units
    float blacksEv = 0.0f;
    float blue = 0.0f;           // 0..1
};

// baseRange: the scene's, stops, 0 = unknown (Local tone's Durand & Dorsey range).
inline SceneTone sceneTone(const ae::Metered& m, const ae::MeterPolicy& p, float baseRange) noexcept {
    const float backlit = ae::backlitSceneWeight(m.sceneEv100, m.highlightNeedEv, p);
    const float cloudyScale = 1.0f - k17uCloudyShare * m.cloudy;
    const float openSun = std::clamp(m.brightLiftEv / k17uBrightLiftEv, 0.0f, 1.0f);
    // Night and dim rooms read as cloudy too (no sunlit part): their own lift keeps its shadows, and so does open sun's.
    const float toneWeight = std::max(backlit * std::max(cloudyScale, openSun),
                                      std::min(1.0f, m.dimLiftEv / k17uDimLiftFullEv) * m.dimScale);
    const float viewCut = ae::viewHighlightsCut(m.brightTenthEv, baseRange) * backlit * cloudyScale;
    const float deepShade = viewCut / ae::kViewHighlightsMost * ae::deepShadeWeight(m.darkTenthEv);
    SceneTone out;
    out.liftEv = m.brightLiftEv + m.guardRecoverEv + m.brightOverEv + m.dimLiftEv;
    out.shadows = k17uShadows * toneWeight + k17uOpenSunShadows * openSun + k17uDeepShadeShadows * deepShade;
    out.rangeCut = k17uRangeCutPerEv * m.guardRecoverEv + k17uBrightOverRangeCutPerEv * m.brightOverEv +
                   k17uDimRangeCutPerEv * std::max(m.dimOverEv, k17uDimRangeLiftShare * m.dimLiftEv);
    out.highlightsCut =
        std::max(k17uDimHighlights * std::min(1.0f, m.dimLiftEv / k17uDimHighlightsFullEv), viewCut);
    out.blacksEv = (1.0f - k17uOpenSunBlacksShare * openSun) * (1.0f - k17uDeepShadeBlacksShare * deepShade) *
                   rawrcam::tonemap_integration::sceneBlacksEv(out.liftEv, toneWeight);
    out.blue = ae::dayBlueWeight(m.sceneEv100) * cloudyScale;
    return out;
}

// Video (Dec 30, Paulo: a pool nearly white in the video and blue in the photo, the middle tones the same): the cut a photo
// of the scene gets for a bright view, from the photo's own meter. f as metered; headroomEv as the recording runs it.
constexpr float k17uVideoTauSec = 2.0f;  // photos ease over k17uShadowsTauSec: in a recording the light would be seen breathing
inline float videoHighlightsCut(const ae::FrameObservation& f, ae::NightLook night, float headroomEv, float baseRange) noexcept {
    auto p = ae::meterPolicyFor(int(ae::Metering::Matrix));
    applyPolicy(p, true, baseRange);
    p.sensorHeadroomEv = std::max(0.0f, headroomEv);
    const auto m = ae::meter(f, night, 0.0f, p);
    if (!m) return 0.0f;
    return ae::viewHighlightsCut(m->brightTenthEv, baseRange) * ae::backlitSceneWeight(m->sceneEv100, m->highlightNeedEv, p) *
           (1.0f - k17uCloudyShare * m->cloudy);
}
// Video in open sun (Dec 30, 16:47, a beach under a clear sky: a photo came out 0.7 EV over the key, the recording 0.3, with
// its brightest 1% at 189 of 255): the photo's open-sun lift (MeterPolicy::brightLiftEv), only as far as the highlights have
// room. A bright view being held down (highlightsCut, slider units) takes it off: that one must not come up.
inline float videoOpenSunLiftEv(float mostEv, float highlightsCut) noexcept {
    return std::max(0.0f, mostEv) * (1.0f - std::clamp(highlightsCut / ae::kViewHighlightsMost, 0.0f, 1.0f));
}

}  // namespace rawrcam::color::luma17u
