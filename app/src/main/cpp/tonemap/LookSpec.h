#pragma once

#include <algorithm>
#include <tonemap/look/LookBake.h>
#include <tonemap/look/LookTonemap.h>

#include <cstddef>
#include <string>
#include <vector>

namespace rawrcam::tonemap_integration {

/**
 * The look the look engine renders (Settings > Experimental > Look Engine), as the app sends it: a fixed float
 * array of controls plus the Look LUT's imported profile id. The same array travels to preview, video and the
 * capture recipe ("lookControls", comma separated), so equal arrays mean equal renders.
 *
 * The tonemap choice is split between the render profile and kTonemap: RAWR NTRL = RawrBase with no tonemap,
 * Technical LUT = UserLut, AgX = AgX, Sigmoid / filmic rgb / Custom curve / Profile curve = RawrBase with kTonemap
 * set (the look table then feeds the shader's tonemap instead of RAWR NTRL's table).
 *
 * Units are darktable's UI units: colour balance rgb % (the module stores them / 100) and degrees, sigmoid
 * contrast, skew, % and degrees, filmic EV and %, colour equalizer degrees and % (gain - 1), base curve nodes
 * 0..1; switches and choices are 0 / 1 / enum values. Missing or non-finite values fall back to darktable's
 * defaults, so a look saved before a control existed renders as it did.
 */
namespace look_controls {
inline constexpr std::size_t kTonemap = 0;      // tonemap::look::Tonemapper (0 none .. 4 Profile curve)
inline constexpr std::size_t kChroma = 1;       // colour balance rgb chroma_global, %
inline constexpr std::size_t kVibrance = 2;     // vibrance, %
inline constexpr std::size_t kSaturation = 3;   // saturation_global, %
inline constexpr std::size_t kBrilliance = 4;   // brilliance_global, %
inline constexpr std::size_t kSigmoidContrast = 5;
inline constexpr std::size_t kSigmoidSkew = 6;
inline constexpr std::size_t kFilmicWhite = 7;     // white relative exposure, EV
inline constexpr std::size_t kFilmicBlack = 8;     // black relative exposure, EV
inline constexpr std::size_t kFilmicContrast = 9;
inline constexpr std::size_t kFilmicLatitude = 10;  // %
inline constexpr std::size_t kCurvePreserve = 11;   // basecurve::Preserve
inline constexpr std::size_t kCurveNodeCount = 12;  // 0: darktable's "neutral" preset
inline constexpr std::size_t kCurveNodes = 13;      // 20 x (x, y)
inline constexpr std::size_t kLookLutStrength = kCurveNodes + 2 * tonemap::tonemappers::basecurve::kMaxNodes;  // 0..1
// Dynamic Range stage (local Laplacian + dehaze, local_tone/LocalLaplacian.h, Dehaze.h): live, no rebake.
inline constexpr std::size_t kDrTarget = kLookLutStrength + 1;  // stops of regional range kept; 0 = automatic off
inline constexpr std::size_t kDrShadows = kDrTarget + 1;         // -100..100
inline constexpr std::size_t kDrHighlights = kDrTarget + 2;      // -100..100
inline constexpr std::size_t kDrDetail = kDrTarget + 3;          // -100..100
inline constexpr std::size_t kDehazeStrength = kDrTarget + 4;    // 0..1, 0 = off
inline constexpr std::size_t kDehazeDistance = kDrTarget + 5;    // 0..1
// --- Appended 2026-12-19: every plain slider and choice the engine implements (darktable UI units). ---
// colour balance rgb (src/iop/colorbalancergb.c dt_iop_colorbalancergb_params_t; % = param x 100, hues in degrees).
// Baked into the look table.
inline constexpr std::size_t kCbHueShift = kDehazeDistance + 1;  // hue_angle, -180..180 deg
inline constexpr std::size_t kCbContrast = kCbHueShift + 1;      // contrast, %
inline constexpr std::size_t kCbChromaRange = kCbContrast + 1;   // chroma_ shadows, mid-tones, highlights, %
inline constexpr std::size_t kCbSaturationRange = kCbChromaRange + 3;   // saturation_ shadows, mid, highlights
inline constexpr std::size_t kCbBrillianceRange = kCbSaturationRange + 3;  // brilliance_ shadows, mid, highlights
// 4 ways, each luminance %, chroma %, hue deg: global offset, shadows lift, highlights gain, power (mid-tones).
inline constexpr std::size_t kCbGlobal = kCbBrillianceRange + 3;
inline constexpr std::size_t kCbShadows = kCbGlobal + 3;
inline constexpr std::size_t kCbHighlights = kCbShadows + 3;
inline constexpr std::size_t kCbMidtones = kCbHighlights + 3;
inline constexpr std::size_t kCbShadowsWeight = kCbMidtones + 3;          // shadows fall-off, 0..300 %
inline constexpr std::size_t kCbHighlightsWeight = kCbShadowsWeight + 1;  // highlights fall-off, 0..300 %
inline constexpr std::size_t kCbMaskGreyFulcrum = kCbHighlightsWeight + 1;  // mask middle-gray fulcrum, %
inline constexpr std::size_t kCbWhiteFulcrum = kCbMaskGreyFulcrum + 1;    // white fulcrum, -16..16 EV
inline constexpr std::size_t kCbGreyFulcrum = kCbWhiteFulcrum + 1;        // contrast gray fulcrum, %
// Scene colour limit (src/iop/channelmixerrgb.c gamut handling). Baked (and the per-pixel stage).
inline constexpr std::size_t kLimitOn = kCbGreyFulcrum + 1;     // 0 / 1
inline constexpr std::size_t kLimitGamut = kLimitOn + 1;        // gamut compression 0..12
inline constexpr std::size_t kLimitClip = kLimitGamut + 1;      // clip negative RGB from gamut, 0 / 1
// colour equalizer (src/iop/colorequal.c, its slider view): 8 nodes red, orange, yellow, green, cyan, blue,
// lavender, magenta. Per-pixel stage, updated with the look table.
inline constexpr std::size_t kEqHue = kLimitClip + 1;           // 8 x hue shift, -180..180 deg
inline constexpr std::size_t kEqSaturation = kEqHue + 8;        // 8 x saturation, -100..100 % (gain - 1)
inline constexpr std::size_t kEqBrightness = kEqSaturation + 8;  // 8 x brightness, -100..100 % (gain - 1)
inline constexpr std::size_t kEqNodePlacement = kEqBrightness + 8;  // hue_shift, -23..23 deg
inline constexpr std::size_t kEqHueSmoothing = kEqNodePlacement + 1;  // smoothing_hue ("hue curve"), 0.05..2
inline constexpr std::size_t kEqWhiteLevel = kEqHueSmoothing + 1;     // white_level, -2..16 EV
// sigmoid (src/iop/sigmoid.c dt_iop_sigmoid_params_t). Live tonemap uniforms.
inline constexpr std::size_t kSigmoidWhite = kEqWhiteLevel + 1;     // target white, 20..1600 %
inline constexpr std::size_t kSigmoidBlack = kSigmoidWhite + 1;     // target black, 0..15 %
inline constexpr std::size_t kSigmoidMethod = kSigmoidBlack + 1;    // color processing: 0 per channel, 1 RGB ratio
inline constexpr std::size_t kSigmoidHuePreservation = kSigmoidMethod + 1;  // preserve hue, 0..100 %
inline constexpr std::size_t kSigmoidInset = kSigmoidHuePreservation + 1;   // red, green, blue attenuation, 0..99 %
inline constexpr std::size_t kSigmoidRotation = kSigmoidInset + 3;          // red, green, blue rotation, deg
inline constexpr std::size_t kSigmoidPurity = kSigmoidRotation + 3;         // recover purity, 0..100 %
// filmic rgb (src/iop/filmicrgb.c dt_iop_filmicrgb_params_t). Live tonemap uniforms.
inline constexpr std::size_t kFilmicGreySource = kSigmoidPurity + 1;     // middle gray luminance, 0..100 %
inline constexpr std::size_t kFilmicGreyTarget = kFilmicGreySource + 1;  // target middle gray, 1..50 %
inline constexpr std::size_t kFilmicBlackTarget = kFilmicGreyTarget + 1;  // target black luminance, 0..20 %
inline constexpr std::size_t kFilmicWhiteTarget = kFilmicBlackTarget + 1;  // target white luminance, 0..1600 %
inline constexpr std::size_t kFilmicHardness = kFilmicWhiteTarget + 1;     // output_power, 1..10
inline constexpr std::size_t kFilmicSaturation = kFilmicHardness + 1;      // extreme luminance saturation, %
inline constexpr std::size_t kFilmicBalance = kFilmicSaturation + 1;       // shadows <-> highlights balance, %
inline constexpr std::size_t kFilmicAutoHardness = kFilmicBalance + 1;     // 0 / 1
inline constexpr std::size_t kFilmicCustomGrey = kFilmicAutoHardness + 1;  // use custom middle-gray values, 0 / 1
inline constexpr std::size_t kFilmicShadows = kFilmicCustomGrey + 1;       // contrast in shadows: 0 hard 1 soft 2 safe
inline constexpr std::size_t kFilmicHighlights = kFilmicShadows + 1;       // contrast in highlights, same
// Profile curve (DNG SDK dng_render SetExposure / SetShadows). Live tonemap uniforms.
inline constexpr std::size_t kProfileExposure = kFilmicHighlights + 1;  // EV
inline constexpr std::size_t kProfileShadows = kProfileExposure + 1;    // shadow clip amount (SDK default 5)
// Grading curves L, R, G, B (tonemap/look/GradingCurves.h): per channel the point count, then 16 x, y pairs in
// stops from mid-grey (unused pairs 0). Fewer than 2 points, or x not increasing, leaves the channel identity.
inline constexpr std::size_t kCurveMaxPoints = 16;
inline constexpr std::size_t kCurveStride = 1 + 2 * kCurveMaxPoints;
inline constexpr std::size_t kGradingCurves = kProfileShadows + 1;
// Rawr 17U fork: EV Local tone takes off the darkest tones (RAWR 17U LUMA: a scene's, never a slider).
inline constexpr std::size_t kDrBlacks = kGradingCurves + 4 * kCurveStride;
inline constexpr std::size_t kCount = kDrBlacks + 1;
static_assert(kCount == 275, "the look format only grows: append, never reorder");
// Defaults of a look that has no Dynamic Range values (older looks): Medium, no dehaze. *Ours*: Medium is the
// look engine's default level (Kotlin LookSettings carries the same default).
inline constexpr float kDefaultDrTarget = 7.0f;
inline constexpr float kDefaultDehazeDistance = 0.2f;
}  // namespace look_controls

struct LookSpec {
    std::vector<float> controls;  // look_controls::kCount values (shorter: the rest default)
    std::string lookLutId;        // imported LUT profile id of the Look LUT; empty: none
    // The camera profile's own tone curve (DCP ProfileToneCurve, (x, y) pairs in [0, 1]) for the Profile curve tonemap.
    // Not part of the controls: it comes from the lens's profile where the picture is rendered. Empty: Adobe's default.
    std::vector<float> profileToneCurve;
};
inline bool operator==(const LookSpec& a, const LookSpec& b) {
    return a.controls == b.controls && a.lookLutId == b.lookLutId && a.profileToneCurve == b.profileToneCurve;
}
inline bool operator!=(const LookSpec& a, const LookSpec& b) { return !(a == b); }

// The look's Dynamic Range stage. Levels Soft / Medium / Strong = targets 9 / 7 / 5 stops (Kotlin
// DynamicRangeLevel); target 0 turns the automatic compression off (the sliders still act).
struct LookDynamicRange {
    float target = look_controls::kDefaultDrTarget;
    float shadows = 0.0f, highlights = 0.0f, detail = 0.0f;
    float blacks = 0.0f;  // Rawr 17U fork: EV off the darkest tones
    float dehazeStrength = 0.0f, dehazeDistance = look_controls::kDefaultDehazeDistance;
    bool localLaplacian() const noexcept { return target > 0.0f || shadows != 0.0f || highlights != 0.0f || detail != 0.0f || blacks > 0.0f; }
    bool dehaze() const noexcept { return dehazeStrength > 0.0f; }
    bool active() const noexcept { return localLaplacian() || dehaze(); }
    bool operator==(const LookDynamicRange& o) const noexcept {
        return target == o.target && shadows == o.shadows && highlights == o.highlights && detail == o.detail && blacks == o.blacks &&
               dehazeStrength == o.dehazeStrength && dehazeDistance == o.dehazeDistance;
    }
    bool operator!=(const LookDynamicRange& o) const noexcept { return !(*this == o); }
};
LookDynamicRange decodeDynamicRange(const LookSpec& spec);

// Rawr 17U fork: the look's Local tone Shadows with what a bright scene adds (the RAWR 17U LUMA look, 0..45). The
// more the look already lifts them the less is added, none from 70 up; a look that darkens them keeps its difference.
inline float withSceneShadows(float look, float scene) noexcept {
    if (!(scene > 0.0f)) return look;
    return look + scene * std::clamp(1.0f - std::max(look, 0.0f) / 70.0f, 0.0f, 1.0f);
}
// Rawr 17U fork: the blacks held down while the scene lifts the rest (Paulo, Dec 24, a party at night: black cloth came
// out grey-blue, the darkest 5% up to 23 of 255 where RAWR NTRL has 11, and people called the photos soft). blacksEv is
// what the scene added to them (sceneBlacksEv), so they land on RAWR NTRL's; less when the look lifts its own shadows.
inline float withSceneBlacks(float look, float lookShadows, float blacksEv) noexcept {
    if (!(blacksEv > 0.0f)) return look;
    return std::min(2.0f, look + blacksEv * std::clamp(1.0f - std::max(lookShadows, 0.0f) / 70.0f, 0.0f, 1.0f));
}
// The exposure the scene added, and what its Shadows do to the darkest tones (0.3 EV at full weight, 0..1). Checked on
// seven photos' DNGs. Off by the Shadows alone, a scene with little room for exposure (sun, 09:07, +0.16 EV) came out
// darker than RAWR NTRL in the shade.
inline float sceneBlacksEv(float liftEv, float shadowsWeight) noexcept {
    return std::clamp(std::max(0.0f, liftEv) + 0.3f * shadowsWeight, 0.0f, 2.0f);
}
// Rawr 17U fork: the look's Range with cutStops taken off, for a scene shown brighter than its highlights allow (against
// the sun): the bright side comes down by about what the exposure went up. Not below 4.5 stops; 0 (automatic off) stays.
inline float withSceneRangeCut(float target, float cutStops) noexcept {
    if (!(target > 0.0f) || !(cutStops > 0.0f)) return target;
    return std::min(target, std::max(4.5f, target - cutStops));
}
// Rawr 17U fork: the look's Local tone Highlights, further down by `cut` (lamps in a dim room).
inline float withSceneHighlightsCut(float look, float cut) noexcept {
    return cut > 0.0f ? std::max(-100.0f, look - cut) : look;
}
// All on a capture's own look, so the photo and its later re-developments render as the viewfinder showed.
void addSceneTone(LookSpec& spec, float shadows, float rangeCut, float highlightsCut = 0.0f, float blacksEv = 0.0f);

// Rawr 17U fork: a deeper blue by day (RAWR 17U LUMA; Paulo, Dec 25: "the blue I am seeing, not whitish"): the colour
// equalizer's blues and some colour for the bright tones, on top of the look's own. weight 0..1.
void addSceneBlue(LookSpec& spec, float weight);

// The controls decoded to engine settings. Invalid tonemap settings fall back to that tonemap's defaults.
struct DecodedLook {
    tonemap::look::LookParams look{};
    tonemap::look::TonemapperSettings tonemapper{};
    float lookLutStrength = 1.0f;
};
// exactEqualizer: run the colour equalizer per pixel (stills; exact) instead of baking it into the look table (the
// viewfinder and video; LookParams::equalizerPerPixel).
DecodedLook decodeLook(const LookSpec& spec, bool exactEqualizer = false);

// Same tonemap kind and Look LUT: an engine built for one renders the other after LookEngineSync::sync (a change
// here needs a new engine: the tonemap is a specialization constant, the Look LUT a chain stage).
bool sameLookStructure(const LookSpec& a, const LookSpec& b);
// Same look table and per-pixel stage (they differ at most in the shader tonemap's settings and the Dynamic
// Range stage, which runs before the look table on its own).
bool sameLookTable(const LookSpec& a, const LookSpec& b);
// Control i changes neither the look table nor the per-pixel stage: a tonemap uniform or the Dynamic Range stage.
bool liveLookControl(std::size_t i);

// "lookControls" recipe text <-> controls.
std::string formatLookControls(const std::vector<float>& controls);
std::vector<float> parseLookControls(const std::string& text);

}  // namespace rawrcam::tonemap_integration
