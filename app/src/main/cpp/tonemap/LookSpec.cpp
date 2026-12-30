#include "tonemap/LookSpec.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <sstream>

namespace rawrcam::tonemap_integration {
namespace {

namespace tm = tonemap::tonemappers;

float at(const LookSpec& spec, std::size_t i, float fallback, float lo, float hi) {
    if (i >= spec.controls.size() || !std::isfinite(spec.controls[i])) return fallback;
    return std::clamp(spec.controls[i], lo, hi);
}

// Missing and non-finite values both mean "default".
bool sameControl(const LookSpec& a, const LookSpec& b, std::size_t i) {
    const bool ha = i < a.controls.size() && std::isfinite(a.controls[i]);
    const bool hb = i < b.controls.size() && std::isfinite(b.controls[i]);
    return ha == hb && (!ha || a.controls[i] == b.controls[i]);
}

}  // namespace

bool sameLookStructure(const LookSpec& a, const LookSpec& b) {
    return a.lookLutId == b.lookLutId && decodeLook(a).tonemapper.kind == decodeLook(b).tonemapper.kind;
}

bool liveLookControl(std::size_t i) {
    namespace c = look_controls;
    const bool tonemapControl = (i >= c::kSigmoidContrast && i < c::kLookLutStrength) ||
                                (i >= c::kSigmoidWhite && i <= c::kProfileShadows);
    const bool dynamicRangeControl = i >= c::kDrTarget && i <= c::kDehazeDistance;
    return tonemapControl || dynamicRangeControl;
}

bool sameLookTable(const LookSpec& a, const LookSpec& b) {
    namespace c = look_controls;
    if (a.lookLutId != b.lookLutId) return false;
    for (std::size_t i = 0; i < c::kCount; ++i) {
        if (!liveLookControl(i) && !sameControl(a, b, i)) return false;
    }
    return true;
}

DecodedLook decodeLook(const LookSpec& spec, bool exactEqualizer) {
    namespace c = look_controls;
    DecodedLook out{};

    // Colour balance rgb globals (darktable $MIN..$MAX, shown x100).
    auto& cb = out.look.colorBalance;
    cb.chroma_global = at(spec, c::kChroma, 0.f, -100.f, 100.f) / 100.0;
    cb.vibrance = at(spec, c::kVibrance, 0.f, -100.f, 100.f) / 100.0;
    cb.saturation_global = at(spec, c::kSaturation, 0.f, -100.f, 100.f) / 100.0;
    cb.brilliance_global = at(spec, c::kBrilliance, 0.f, -100.f, 100.f) / 100.0;
    // The rest of colour balance rgb: darktable's $MIN..$MAX and $DEFAULT (src/iop/colorbalancergb.c), shown x100
    // where its slider format is "%".
    // The default maps back to the exact double (18.45f / 100 is not 0.1845, and colour balance is only skipped
    // when every param equals its default, ColorBalanceRgb.h isNeutral).
    const auto pct = [&](std::size_t i, double def, float lo, float hi) {
        const float shownDefault = static_cast<float>(def * 100.0);
        const float v = at(spec, i, shownDefault, lo, hi);
        return v == shownDefault ? def : v / 100.0;
    };
    cb.hue_angle = at(spec, c::kCbHueShift, 0.f, -180.f, 180.f);
    cb.contrast = pct(c::kCbContrast, 0.0, -100.f, 100.f);
    double* chroma[3] = {&cb.chroma_shadows, &cb.chroma_midtones, &cb.chroma_highlights};
    double* saturation[3] = {&cb.saturation_shadows, &cb.saturation_midtones, &cb.saturation_highlights};
    double* brilliance[3] = {&cb.brilliance_shadows, &cb.brilliance_midtones, &cb.brilliance_highlights};
    for (std::size_t k = 0; k < 3; ++k) {
        *chroma[k] = pct(c::kCbChromaRange + k, 0.0, -100.f, 100.f);
        *saturation[k] = pct(c::kCbSaturationRange + k, 0.0, -100.f, 100.f);
        *brilliance[k] = pct(c::kCbBrillianceRange + k, 0.0, -100.f, 100.f);
    }
    struct Way {
        std::size_t index;
        double *Y, *C, *H;
    };
    const Way ways[4] = {{c::kCbGlobal, &cb.global_Y, &cb.global_C, &cb.global_H},
                         {c::kCbShadows, &cb.shadows_Y, &cb.shadows_C, &cb.shadows_H},
                         {c::kCbHighlights, &cb.highlights_Y, &cb.highlights_C, &cb.highlights_H},
                         {c::kCbMidtones, &cb.midtones_Y, &cb.midtones_C, &cb.midtones_H}};
    for (const Way& w : ways) {
        *w.Y = pct(w.index, 0.0, -100.f, 100.f);
        *w.C = pct(w.index + 1, 0.0, 0.f, 100.f);
        *w.H = at(spec, w.index + 2, 0.f, 0.f, 360.f);
    }
    cb.shadows_weight = pct(c::kCbShadowsWeight, 1.0, 0.f, 300.f);
    cb.highlights_weight = pct(c::kCbHighlightsWeight, 1.0, 0.f, 300.f);
    cb.mask_grey_fulcrum = pct(c::kCbMaskGreyFulcrum, 0.1845, 0.f, 100.f);
    cb.white_fulcrum = at(spec, c::kCbWhiteFulcrum, 0.f, -16.f, 16.f);
    // darktable allows 0, but 0 with contrast 0 renders black there (ColorBalanceRgb.h); keep it just above.
    cb.grey_fulcrum = pct(c::kCbGreyFulcrum, 0.1845, 0.01f, 100.f);

    // Scene colour limit: darktable colour calibration "gamut compression" ($MIN 0 $MAX 12 $DEFAULT 1) and "clip
    // negative RGB from gamut" ($DEFAULT TRUE), src/iop/channelmixerrgb.c; the on switch is ours (default on).
    auto& limit = out.look.limit;
    limit.on = at(spec, c::kLimitOn, 0.f, 0.f, 1.f) >= 0.5f;
    limit.gamut = at(spec, c::kLimitGamut, 1.f, 0.f, 12.f);
    limit.clip = at(spec, c::kLimitClip, 1.f, 0.f, 1.f) >= 0.5f;

    // colour equalizer nodes as its slider view shows them (src/iop/colorequal.c _init_sliders: saturation and
    // brightness "%" with offset -100, i.e. (gain - 1) x 100; params $MIN 0 $MAX 2 $DEFAULT 1; hue -180..180 deg).
    auto& eq = out.look.colorEqualizer;
    for (std::size_t k = 0; k < tonemap::look::colorequal::kNodes; ++k) {
        eq.hue[k] = at(spec, c::kEqHue + k, 0.f, -180.f, 180.f);
        eq.sat[k] = 1.f + at(spec, c::kEqSaturation + k, 0.f, -100.f, 100.f) / 100.f;
        eq.bright[k] = 1.f + at(spec, c::kEqBrightness + k, 0.f, -100.f, 100.f) / 100.f;
    }
    eq.hueShift = at(spec, c::kEqNodePlacement, 0.f, -23.f, 23.f);
    eq.smoothingHue = at(spec, c::kEqHueSmoothing, 1.f, 0.05f, 2.f);
    eq.whiteLevel = at(spec, c::kEqWhiteLevel, 1.f, -2.f, 16.f);

    // Grading curves: a channel with fewer than two points, or points that do not increase in x, stays identity.
    for (std::size_t ch = 0; ch < tonemap::look::curves::kChannels; ++ch) {
        const std::size_t base = c::kGradingCurves + ch * c::kCurveStride;
        const int n = static_cast<int>(std::lround(at(spec, base, 0.f, 0.f, static_cast<float>(c::kCurveMaxPoints))));
        if (n < 2) continue;
        tonemap::look::CurvePoints points;
        points.n = n;
        for (int k = 0; k < n; ++k) {
            const std::size_t i = base + 1 + 2 * static_cast<std::size_t>(k);
            points.p[k].x = at(spec, i, 0.f, tonemap::look::curves::kSpanMin, tonemap::look::curves::kSpanMax);
            points.p[k].y = at(spec, i + 1, 0.f, tonemap::look::curves::kSpanMin, tonemap::look::curves::kSpanMax);
        }
        std::sort(points.p.begin(), points.p.begin() + n,
                  [](const auto& a, const auto& b) { return a.x < b.x; });
        tonemap::look::HermiteCurve prepared;
        if (tonemap::look::buildHermite(points, prepared)) out.look.curves.ch[ch] = points;
    }

    auto& t = out.tonemapper;
    t.kind = static_cast<tonemap::look::Tonemapper>(std::lround(at(spec, c::kTonemap, 0.f, 0.f, 4.f)));

    t.sigmoid.contrast = at(spec, c::kSigmoidContrast, t.sigmoid.contrast, 0.1f, 10.f);
    t.sigmoid.skew = at(spec, c::kSigmoidSkew, t.sigmoid.skew, -1.f, 1.f);
    t.sigmoid.whiteTarget = at(spec, c::kSigmoidWhite, t.sigmoid.whiteTarget, 20.f, 1600.f);
    t.sigmoid.blackTarget = at(spec, c::kSigmoidBlack, t.sigmoid.blackTarget, 0.f, 15.f);
    t.sigmoid.method = std::lround(at(spec, c::kSigmoidMethod, 0.f, 0.f, 1.f)) == 1 ? tm::sigmoid::Method::RgbRatio
                                                                                  : tm::sigmoid::Method::PerChannel;
    t.sigmoid.huePreservation = at(spec, c::kSigmoidHuePreservation, t.sigmoid.huePreservation, 0.f, 100.f);
    // Primaries: darktable shows attenuation and purity x100 (%) and rotation in degrees (RAD_2_DEG factor).
    constexpr float kDegToRad = 3.14159265358979323846f / 180.f;
    for (std::size_t k = 0; k < 3; ++k) {
        t.sigmoid.inset[k] = at(spec, c::kSigmoidInset + k, 0.f, 0.f, 99.f) / 100.f;
        t.sigmoid.rotation[k] = at(spec, c::kSigmoidRotation + k, 0.f, -0.4f / kDegToRad, 0.4f / kDegToRad) * kDegToRad;
        t.sigmoid.rotation[k] = std::clamp(t.sigmoid.rotation[k], -0.4f, 0.4f);
    }
    t.sigmoid.purity = at(spec, c::kSigmoidPurity, 0.f, 0.f, 100.f) / 100.f;
    if (!tm::sigmoid::valid(t.sigmoid)) t.sigmoid = {};

    t.filmic.whitePointSource = at(spec, c::kFilmicWhite, t.filmic.whitePointSource, 0.1f, 16.f);
    t.filmic.blackPointSource = at(spec, c::kFilmicBlack, t.filmic.blackPointSource, -16.f, -0.1f);
    t.filmic.contrast = at(spec, c::kFilmicContrast, t.filmic.contrast, 0.f, 5.f);
    t.filmic.latitude = at(spec, c::kFilmicLatitude, t.filmic.latitude, 0.01f, 99.f);
    t.filmic.greyPointSource = at(spec, c::kFilmicGreySource, t.filmic.greyPointSource, 0.f, 100.f);
    t.filmic.greyPointTarget = at(spec, c::kFilmicGreyTarget, t.filmic.greyPointTarget, 1.f, 50.f);
    t.filmic.blackPointTarget = at(spec, c::kFilmicBlackTarget, t.filmic.blackPointTarget, 0.f, 20.f);
    t.filmic.whitePointTarget = at(spec, c::kFilmicWhiteTarget, t.filmic.whitePointTarget, 0.f, 1600.f);
    t.filmic.outputPower = at(spec, c::kFilmicHardness, t.filmic.outputPower, 1.f, 10.f);
    t.filmic.saturation = at(spec, c::kFilmicSaturation, t.filmic.saturation, -200.f, 200.f);
    t.filmic.balance = at(spec, c::kFilmicBalance, t.filmic.balance, -50.f, 50.f);
    t.filmic.autoHardness = at(spec, c::kFilmicAutoHardness, 1.f, 0.f, 1.f) >= 0.5f;
    t.filmic.customGrey = at(spec, c::kFilmicCustomGrey, 0.f, 0.f, 1.f) >= 0.5f;
    t.filmic.shadows = static_cast<tm::filmic::Curve>(std::lround(at(spec, c::kFilmicShadows, 0.f, 0.f, 2.f)));
    t.filmic.highlights = static_cast<tm::filmic::Curve>(std::lround(at(spec, c::kFilmicHighlights, 0.f, 0.f, 2.f)));
    if (!tm::filmic::valid(t.filmic)) t.filmic = {};

    t.curve.preserve = static_cast<tm::basecurve::Preserve>(
        std::lround(at(spec, c::kCurvePreserve, static_cast<float>(t.curve.preserve), 0.f, 6.f)));
    const int count = static_cast<int>(std::lround(at(spec, c::kCurveNodeCount, 0.f, 0.f, tm::basecurve::kMaxNodes)));
    if (count > 0) {
        tm::basecurve::Params curve{};
        curve.preserve = t.curve.preserve;
        curve.count = count;
        for (int i = 0; i < count; ++i) {
            curve.nodes[i].x = at(spec, c::kCurveNodes + 2 * i, -1.f, -1.f, 2.f);
            curve.nodes[i].y = at(spec, c::kCurveNodes + 2 * i + 1, -1.f, -1.f, 2.f);
        }
        if (tm::basecurve::valid(curve)) t.curve = curve;  // else darktable's neutral (it keeps its table too)
    }

    // Profile curve: DNG SDK dng_render exposure (stops) and shadows ($DEFAULT 5, dng_render.cpp). Ranges ours: the SDK
    // sets none (it clamps the shadow black to 0.99 x white).
    t.profile.exposure = at(spec, c::kProfileExposure, t.profile.exposure, -4.f, 4.f);
    t.profile.shadows = at(spec, c::kProfileShadows, t.profile.shadows, 0.f, 100.f);
    t.profile.toneCurve = spec.profileToneCurve;  // an invalid curve falls back to Adobe's default when compiled

    out.lookLutStrength = at(spec, c::kLookLutStrength, 1.f, 0.f, 1.f);
    out.look.equalizerPerPixel = exactEqualizer;
    return out;
}

LookDynamicRange decodeDynamicRange(const LookSpec& spec) {
    namespace c = look_controls;
    LookDynamicRange out{};
    const float target = at(spec, c::kDrTarget, c::kDefaultDrTarget, 0.f, 16.f);
    out.target = target > 0.0f ? std::max(target, 1.0f) : 0.0f;
    out.shadows = at(spec, c::kDrShadows, 0.f, -100.f, 100.f);
    out.highlights = at(spec, c::kDrHighlights, 0.f, -100.f, 100.f);
    out.detail = at(spec, c::kDrDetail, 0.f, -100.f, 100.f);
    out.blacks = at(spec, c::kDrBlacks, 0.f, 0.f, 2.f);
    out.dehazeStrength = at(spec, c::kDehazeStrength, 0.f, 0.f, 1.f);
    out.dehazeDistance = at(spec, c::kDehazeDistance, c::kDefaultDehazeDistance, 0.f, 1.f);
    return out;
}

void addSceneTone(LookSpec& spec, float shadows, float rangeCut, float highlightsCut, float blacksEv) {
    namespace c = look_controls;
    if (!(shadows > 0.0f) && !(rangeCut > 0.0f) && !(highlightsCut > 0.0f)) return;
    const auto dr = decodeDynamicRange(spec);
    if (!(dr.target > 0.0f) && dr.shadows == 0.0f) return;  // Local tone switched off
    // An older look has fewer values than the Local tone's: the ones in between take their defaults.
    constexpr std::size_t last = std::max(c::kDrShadows, c::kDrHighlights);
    if (spec.controls.size() <= last) {
        if (spec.controls.size() <= c::kLookLutStrength) return;  // too old to extend safely
        spec.controls.resize(last + 1, 0.0f);
    }
    spec.controls[c::kDrTarget] = withSceneRangeCut(dr.target, rangeCut);
    spec.controls[c::kDrShadows] = withSceneShadows(dr.shadows, shadows);
    spec.controls[c::kDrHighlights] = withSceneHighlightsCut(dr.highlights, highlightsCut);
    // Only a look of the full length can carry it: filling the values in between with 0 would change their defaults.
    if (spec.controls.size() == c::kDrBlacks) spec.controls.push_back(0.0f);
    if (spec.controls.size() > c::kDrBlacks)
        spec.controls[c::kDrBlacks] = withSceneBlacks(dr.blacks, dr.shadows, blacksEv);
}

void addSceneBlue(LookSpec& spec, float weight) {
    namespace c = look_controls;
    // Fitted on four photos at once (Paulo, Dec 25; GCam's beside three of them). Next to GCam's the clouds were grey and
    // leaned to green-blue, with the whites the same: colour for the bright tones, and cyan and blue turned away from
    // green. A dark sky must not follow: more saturation, darker blues and vibrance for all tones made it navy (12:39).
    // Lavender, where only the deepest sky reaches, lifts it instead.
    // Half of that fit since Dec 30: in full, Paulo found the blue too strong in many photos; chosen side by side on two
    // beach photos.
    struct Node {
        std::size_t index;
        float hueDeg, saturation, brightness;  // %, as the look's sliders
    };
    constexpr Node kNodes[] = {{4, 8.0f, 5.0f, -5.0f}, {5, 6.0f, 5.0f, 0.0f}, {6, 0.0f, -10.0f, 25.0f}};  // cyan, blue, lavender
    constexpr float kChromaHighlights = 30.0f;  // %
    constexpr float kShare = 0.5f;
    // Only a look that has the equalizer's values: filling the ones in between with 0 would change their defaults.
    if (!(weight > 0.0f) || spec.controls.size() <= c::kEqWhiteLevel) return;
    const auto add = [&](std::size_t control, float amount, float limit) {
        auto& value = spec.controls[control];
        value = std::clamp(value + amount * weight * kShare, -limit, limit);
    };
    for (const Node& node : kNodes) {
        add(c::kEqHue + node.index, node.hueDeg, 180.0f);
        add(c::kEqSaturation + node.index, node.saturation, 100.0f);
        add(c::kEqBrightness + node.index, node.brightness, 100.0f);
    }
    add(c::kCbChromaRange + 2, kChromaHighlights, 100.0f);
}

std::string formatLookControls(const std::vector<float>& controls) {
    std::ostringstream s;
    s.precision(9);
    for (std::size_t i = 0; i < controls.size(); ++i) s << (i ? "," : "") << controls[i];
    return s.str();
}

std::vector<float> parseLookControls(const std::string& text) {
    std::vector<float> out;
    const char* p = text.c_str();
    while (*p && out.size() < look_controls::kCount) {
        char* end = nullptr;
        const float v = std::strtof(p, &end);
        if (end == p) break;
        out.push_back(v);
        p = end;
        while (*p == ',' || *p == ' ') ++p;
    }
    return out;
}

}  // namespace rawrcam::tonemap_integration
