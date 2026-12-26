#pragma once
#include <array>
#include <cmath>
#include <stdexcept>

#include "tonemap/AdaptiveTone.h"
#include "tonemap/Agx.h"
#include "tonemap/color/ColorSpace.h"

namespace tonemap {

// Realtime photographic controls plus externally supplied AE post gain.
// aePostGain is capture-controller output, not an aesthetic default or sensor gain.
// Supported external AE post-gain range is 0 < gain <= 16x.
// 16x linear gain is +4 EV (log2(16) = 4). Applications integrating an
// exposure controller must configure its maximum post gain at or below this
// value; TonemapEngine rejects larger values and never silently clamps them.
// 64 = the 4x HAL post-gain cap times HDR+ Bracketed's 4 EV headroom lift.
inline constexpr float kMaxAePostGain = 64.0f;

// AgX writes outputSpace.transfer (sRGB or Rec.709) from a parametric curve
// instead of the RAWR NTRL LUT; see Agx.h.
enum class RenderTransform : unsigned { Existing = 0, SRgb = 1, Rec709 = 2, Log = 3, AgX = 4 };

// Local tone mapping (native/local_tone exposure fusion), applied to the
// scene-linear image before this tonemap; carried here so captures, recipes
// and the editor replay it with the rest of the tone. shadowsEv 0 = off
// (the adaptive curve applies instead). New fields append to the historical
// two-float prefix; CaptureJob accepts both journal layouts.
struct LocalToneParams {
    float shadowsEv = 0.0f;     // brighter synthetic exposure (EV), already noise-limited
    float highlightsEv = 2.0f;  // darker synthetic exposure (EV)
    float sigma = 5.0f;
    unsigned coarsestMip = 6;
    unsigned boostLocalContrast = 0;
    float shadowDetail = 0.75f;  // Rawr 17U fork: fine detail kept in flat dark areas (FusionParams::shadowDetail), 0..1
};

// Rawr 17U fork: how the shot was metered, for the photo's details only (ProcessingParameters.h); no render reads it.
struct ExposureNote {
    int mode = -1;        // -1 unknown (not printed), 0 Rawr AE auto, 1 shutter priority, 2 ISO priority, 3 manual, 4 device AE
    int metering = 0;     // 0 Matrix, 1 Centre, 2 Average, 3 Highlight, 4 a spot
    int focusArea = 0;    // 1: Matrix leaned to a tapped or face focus area
    float userEv = 0.0f;  // the user's exposure compensation
    // The RAWR 17U LUMA look (appended; journals accept the note without them): on, and what its daylight adjustments did.
    int tuned17u = 0;
    float brightLiftEv = 0.0f;   // exposure raised, EV
    float sceneShadows = 0.0f;   // Local tone Shadows added to the look's, slider units
    // Appended after it (journals accept the note without these too), all >= 0:
    float sceneRangeCut = 0.0f;       // stops taken off Local tone's Range
    float sceneHighlightsCut = 0.0f;  // taken off its Highlights, slider units
    float sceneBlacksEv = 0.0f;       // EV taken off the darkest tones
    float sceneBlue = 0.0f;           // share of the deeper daylight blue, 0..1
};

struct TonemapParams {
    float exposureEV;
    // Photographic tone controls are conventional -100..+100 values.
    // Historical field names are retained to avoid a broad API/JNI rename.
    float blackPointEV;     // Blacks UI
    float shadowLiftEV;     // Shadows UI
    float midtoneLiftEV;    // Midtones UI
    float contrast;         // Contrast UI
    // HDR+ Bracketed highlight layer, render time only (the persisted value is always 0, which keeps the byte layout
    // CaptureJob persists for pending jobs): the merged output was scaled down by this many EV to hold the layer, so the
    // reference's clip point sits this far below 1. The SDR render compresses the scene luminance above that clip point into
    // half this range (tone/tonemap.comp), so the layer's extra highlight range lands under display white instead of on it.
    // 0 = off.
    float highlightShoulderEv;
    float whitePointEV;     // Whites UI
    // Independent tone-shaping control. It never enables, tunes, or re-runs RAW
    // channel reconstruction; negative values compress scene-linear highlights.
    float highlightBiasEV;  // Highlights UI
    float saturation;       // Saturation UI, conventional -100..+100
    float vibrance;         // Vibrance UI, conventional -100..+100

    // Externally supplied downstream linear gain from the exposure controller.
    // Identity is 1.0. Supported range: 0 < aePostGain <= kMaxAePostGain.
    // This is NOT sensor gain and does not imply SNR improvement. TonemapEngine
    // rejects out-of-range values; it never silently clamps AE decisions.
    // Kept separate from exposureEV even though both shift pre-tone scene exposure.
    float aePostGain = 1.0f;
    RenderTransform renderTransform = RenderTransform::Existing;
    color::ColorSpace outputSpace{};
    AdaptiveToneParams adaptiveTone{};
    // Read only by RenderTransform::AgX.
    AgxParams agx{};
    // Appended (capture journals accept the shorter layout).
    LocalToneParams localTone{};
    ExposureNote exposureNote{};
};

// Renderer configuration. These values describe the current validated rendering
// model rather than user slider state. They can be replaced without changing
// the public control semantics or recompiling shaders.
struct TonemapConfig {
    float middleGray;
    float vibranceStrength;
    float vibranceShadowStart;
    float vibranceShadowEnd;
};

struct TonemapPreset {
    TonemapParams params;
    TonemapConfig config;
};

namespace TonemapPresets {
// Synthetic/hardware-validated V1.3 baseline. Deliberately not named Natural:
// real-camera calibration has not happened yet.
constexpr TonemapPreset NeutralBaseline() noexcept {
    return {
        {        /* params */
         0.0f,   // exposureEV
         0.0f,   // Blacks UI
         0.0f,   // Shadows UI
         0.0f,   // Midtones UI
         0.0f,   // Contrast UI
         0.0f,   // highlightShoulderEv
         0.0f,   // Whites UI
         0.0f,   // Highlights UI
         0.0f,   // saturation UI
         0.0f,   // vibrance UI
         1.0f},  // aePostGain
        {        /* config */
         0.18f,  // middleGray
         0.85f,  // vibranceStrength (+100 weak-color boost, as Saturation+100)
         0.02f,  // vibranceShadowStart
         0.10f}  // vibranceShadowEnd
    };
}
}  // namespace TonemapPresets

}  // namespace tonemap
