// darktable sigmoid tone mapper, CPU reference. Sources and conventions: tonemap/tonemappers/Sigmoid.h.
#include "tonemap/tonemappers/Sigmoid.h"

#include <cmath>

#include "tonemap/Agx.h"              // agx_detail: custom_primaries.c, primaries -> matrix
#include "tonemap/look/ColorBalanceRgb.h"  // darktable's work profile matrices (lcms, float-rounded)

namespace tonemap::tonemappers::sigmoid {
namespace {

constexpr float MIDDLE_GREY = 0.1845f;
constexpr float DT_ONE_THIRD = 0x1.555556p-2f;  // darktable common/math.h

inline float sum3f(const color::Vec3& a) { return a[0] + a[1] + a[2]; }
inline float mean3f(const color::Vec3& a) { return sum3f(a) * DT_ONE_THIRD; }
inline float min3f(const color::Vec3& a) { return std::fmin(std::fmin(a[0], a[1]), a[2]); }

inline color::Vec3 apply(const color::Mat3& m, const color::Vec3& v) {
    return {m[0] * v[0] + m[1] * v[1] + m[2] * v[2], m[3] * v[0] + m[4] * v[1] + m[5] * v[2],
            m[6] * v[0] + m[7] * v[1] + m[8] * v[2]};
}

// _generalized_loglogistic_sigmoid
inline float loglogistic(float value, float magnitude, float paperExp, float filmFog, float filmPower,
                         float paperPower) {
    const float clampedValue = std::fmax(value, 0.0f);
    const float filmResponse = std::pow(filmFog + clampedValue, filmPower);
    const float paperResponse = magnitude * std::pow(filmResponse / (paperExp + filmResponse), paperPower);
    return std::isnan(paperResponse) ? magnitude : paperResponse;
}

// _compute_curve (float, darktable's operation order)
void computeCurve(Compiled& d, float contrast, float skew, float whiteTarget) {
    const float refFilmPower = contrast;
    const float refPaperPower = 1.0f;
    const float refMagnitude = 1.0f;
    const float refFilmFog = 0.0f;
    const float refPaperExposure =
        std::pow(refFilmFog + MIDDLE_GREY, refFilmPower) * ((refMagnitude / MIDDLE_GREY) - 1.0f);
    const float delta = 1e-6f;
    const float refSlope = (loglogistic(MIDDLE_GREY + delta, refMagnitude, refPaperExposure, refFilmFog,
                                        refFilmPower, refPaperPower) -
                            loglogistic(MIDDLE_GREY - delta, refMagnitude, refPaperExposure, refFilmFog,
                                        refFilmPower, refPaperPower)) /
                           2.0f / delta;

    d.paperPower = std::pow(5.0f, -skew);

    const float tempFilmPower = 1.0f;
    const float tempWhiteTarget = whiteTarget;
    const float tempWhiteGreyRelation = std::pow(tempWhiteTarget / MIDDLE_GREY, 1.0f / d.paperPower) - 1.0f;
    const float tempPaperExposure = std::pow(MIDDLE_GREY, tempFilmPower) * tempWhiteGreyRelation;
    const float tempSlope = (loglogistic(MIDDLE_GREY + delta, tempWhiteTarget, tempPaperExposure, refFilmFog,
                                         tempFilmPower, d.paperPower) -
                             loglogistic(MIDDLE_GREY - delta, tempWhiteTarget, tempPaperExposure, refFilmFog,
                                         tempFilmPower, d.paperPower)) /
                            2.0f / delta;

    d.filmPower = refSlope / tempSlope;

    d.whiteTarget = whiteTarget;
    const float whiteGreyRelation = std::pow(d.whiteTarget / MIDDLE_GREY, 1.0f / d.paperPower) - 1.0f;
    const float whiteBlackRelation = std::pow(d.blackTarget / d.whiteTarget, -1.0f / d.paperPower) - 1.0f;

    d.filmFog = MIDDLE_GREY * std::pow(whiteGreyRelation, 1.0f / d.filmPower) /
                (std::pow(whiteBlackRelation, 1.0f / d.filmPower) - std::pow(whiteGreyRelation, 1.0f / d.filmPower));
    d.paperExposure = std::pow(d.filmFog + MIDDLE_GREY, d.filmPower) * whiteGreyRelation;
}

color::Mat3 toFloat(const agx_detail::M3& m) {
    color::Mat3 r{};
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) r[3 * i + j] = float(m[i][j]);
    return r;
}

// darktable's work profile as _calculate_adjusted_primaries reads it (iop_profile.c _ioppr_generate_profile_info):
// matrix_out from lcms, primaries / whitepoint from the lcms colorant / media white tags through
// dt_colorspaces_get_primaries_and_whitepoint_from_profile -> cmsCIEXYZ_to_xy -> dt_D50_XYZ_to_xyY, which clamps
// negative XYZ to 0 first. The D50-adapted Rec2020 red has Z = -0.0019, so darktable's red primary is not the
// one its matrix holds (x 0.70705 instead of 0.70849), and even at zero inset and rotation base_to_rendering is
// not the identity (blue row picks up 0.0024 x red). Kept: it is what darktable renders (a visible lift of
// blue in very bright saturated reds).
struct WorkProfile {
    agx_detail::BaseProfile xy;  // primaries + whitepoint (toXyz unused)
    agx_detail::M3 xyzToRgb;     // matrix_out
};
const WorkProfile& workProfile() {
    static const WorkProfile w = [] {
        WorkProfile p{};
        const look::Mat3d& toXyz = look::workingRgbToXyzD50();
        for (int c = 0; c < 3; c++) {
            double X = std::fmax(double(float(toXyz[0][c])), 0.0), Y = std::fmax(double(float(toXyz[1][c])), 0.0),
                   Z = std::fmax(double(float(toXyz[2][c])), 0.0);
            const double sum = X + Y + Z;
            p.xy.primaries[c] = {double(float(X / sum)), double(float(Y / sum))};
        }
        const double d50[3] = {0.9642, 1.0, 0.8249};  // lcms media white tag (cmsD50_XYZ)
        const double wsum = d50[0] + d50[1] + d50[2];
        p.xy.white = {double(float(d50[0] / wsum)), double(float(d50[1] / wsum))};
        const look::Mat3d& out = look::workingXyzD50ToRgb();
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++) p.xyzToRgb[i][j] = out[i][j];
        return p;
    }();
    return w;
}

// _calculate_adjusted_primaries with base profile = pipe work profile (pipe_to_base = identity).
// Matrices in double, stored as float.
void adjustedPrimaries(const Params& p, Compiled& c) {
    using namespace agx_detail;
    const WorkProfile& base = workProfile();
    const std::array<double, 3> white = xyToXyz(base.xy.white);
    std::array<V2, 3> custom{};
    for (int i = 0; i < 3; i++) custom[i] = rotateAndScalePrimary(base.xy, 1.0 - p.inset[i], p.rotation[i], i);
    c.baseToRendering = toFloat(mul(base.xyzToRgb, rgbToXyz(custom, white)));
    for (int i = 0; i < 3; i++) {
        const double scaling = 1.0 - double(p.purity) * p.inset[i];
        custom[i] = rotateAndScalePrimary(base.xy, scaling, p.rotation[i], i);
    }
    c.renderingToBase = toFloat(inverse(mul(base.xyzToRgb, rgbToXyz(custom, white))));
}

// _desaturate_negative_values
color::Vec3 desaturateNegative(const color::Vec3& in) {
    const float pixelAverage = std::fmax(mean3f(in), 0.0f);
    const float minValue = min3f(in);
    const float saturationFactor = minValue < 0.0f ? -pixelAverage / (minValue - pixelAverage) : 1.0f;
    color::Vec3 out{};
    for (int c = 0; c < 3; c++) out[c] = pixelAverage + saturationFactor * (in[c] - pixelAverage);
    return out;
}

struct Order {
    int min, mid, max;
};
// _pixel_channel_order
Order channelOrder(const color::Vec3& v) {
    if (v[0] >= v[1]) {
        if (v[1] > v[2]) return {2, 1, 0};
        if (v[2] > v[0]) return {1, 0, 2};
        if (v[2] > v[1]) return {1, 2, 0};
        return {2, 1, 0};
    }
    if (v[0] >= v[2]) return {2, 0, 1};
    if (v[2] > v[1]) return {0, 1, 2};
    return {0, 2, 1};
}

// _preserve_hue_and_energy
color::Vec3 preserveHueAndEnergy(const color::Vec3& in, const color::Vec3& pc, const Order o, float hue) {
    const float chroma = in[o.max] - in[o.min];
    const float midscale = chroma != 0.f ? (in[o.mid] - in[o.min]) / chroma : 0.f;
    const float fullHueCorrection = pc[o.min] + (pc[o.max] - pc[o.min]) * midscale;
    const float naiveHueMid = (1.0f - hue) * pc[o.mid] + hue * fullHueCorrection;

    const float perChannelEnergy = sum3f(pc);
    const float naiveHueEnergy = pc[o.min] + naiveHueMid + pc[o.max];
    const float inMinPlusMid = in[o.min] + in[o.mid];
    const float blendFactor = inMinPlusMid != 0.f ? 2.0f * in[o.min] / inMinPlusMid : 0.f;
    const float energyTarget = blendFactor * perChannelEnergy + (1.0f - blendFactor) * naiveHueEnergy;

    color::Vec3 out{};
    if (naiveHueMid <= pc[o.mid]) {
        const float correctedMid =
            ((1.0f - hue) * pc[o.mid] + hue * (midscale * pc[o.max] + (1.0f - midscale) * (energyTarget - pc[o.max]))) /
            (1.0f + hue * (1.0f - midscale));
        out[o.min] = energyTarget - pc[o.max] - correctedMid;
        out[o.mid] = correctedMid;
        out[o.max] = pc[o.max];
    } else {
        const float correctedMid =
            ((1.0f - hue) * pc[o.mid] + hue * (pc[o.min] * (1.0f - midscale) + midscale * (energyTarget - pc[o.min]))) /
            (1.0f + hue * midscale);
        out[o.min] = pc[o.min];
        out[o.mid] = correctedMid;
        out[o.max] = energyTarget - pc[o.min] - correctedMid;
    }
    return out;
}

}  // namespace

Params preset(Preset which) {
    Params p{};
    switch (which) {
        case Preset::Default:
            break;
        case Preset::NeutralGray:
            p.contrast = 1.22f;
            p.skew = 0.65f;
            break;
        case Preset::Aces100NitLike:
            p.contrast = 1.6f;
            p.skew = -0.2f;
            p.huePreservation = 0.0f;
            break;
        case Preset::Reinhard:
            p.contrast = 1.0f;
            p.skew = 0.0f;
            p.huePreservation = 0.0f;
            p.method = Method::RgbRatio;
            break;
        case Preset::Smooth:
            p.contrast = 1.5f;
            p.skew = -0.2f;
            p.huePreservation = 0.0f;
            p.inset = {0.1f, 0.1f, 0.15f};
            // deg2radf(): deg * M_PI_F / 180.f
            p.rotation = {2.f * 3.14159265358979323846f / 180.f, -1.f * 3.14159265358979323846f / 180.f,
                          -3.f * 3.14159265358979323846f / 180.f};
            p.purity = 0.0f;
            break;
    }
    return p;
}

bool valid(const Params& p) noexcept {
    const auto in = [](float v, float lo, float hi) { return std::isfinite(v) && v >= lo && v <= hi; };
    bool ok = in(p.contrast, 0.1f, 10.0f) && in(p.skew, -1.0f, 1.0f) && in(p.whiteTarget, 20.0f, 1600.0f) &&
              in(p.blackTarget, 0.0f, 15.0f) && in(p.huePreservation, 0.0f, 100.0f) && in(p.purity, 0.0f, 1.0f) &&
              (p.method == Method::PerChannel || p.method == Method::RgbRatio);
    for (int i = 0; i < 3; i++) ok = ok && in(p.inset[i], 0.0f, 0.99f) && in(p.rotation[i], -0.4f, 0.4f);
    return ok;
}

Compiled compile(const Params& p) {
    Compiled c{};
    c.blackTarget = 0.01f * p.blackTarget;
    computeCurve(c, p.contrast, p.skew, 0.01f * p.whiteTarget);
    c.method = p.method;
    c.huePreservation = std::fmin(std::fmax(0.01f * p.huePreservation, 0.0f), 1.0f);
    adjustedPrimaries(p, c);
    return c;
}

SigmoidGpu packGpu(const Compiled& c) {
    SigmoidGpu g{};
    const float curve[4] = {c.whiteTarget, c.paperExposure, c.filmFog, c.filmPower};
    const float config[4] = {c.paperPower, c.blackTarget, c.huePreservation, c.method == Method::RgbRatio ? 1.f : 0.f};
    for (int i = 0; i < 4; i++) {
        g.curve[i] = curve[i];
        g.config[i] = config[i];
    }
    for (int col = 0; col < 3; col++)
        for (int row = 0; row < 3; row++) {
            g.baseToRendering[4 * col + row] = c.baseToRendering[3 * row + col];
            g.renderingToBase[4 * col + row] = c.renderingToBase[3 * row + col];
        }
    g.baseToRendering[15] = g.renderingToBase[15] = 1.f;
    return g;
}

float curve(const Compiled& c, float x) {
    return loglogistic(x, c.whiteTarget, c.paperExposure, c.filmFog, c.filmPower, c.paperPower);
}

color::Vec3 render(const Compiled& c, color::Vec3 in) {
    if (c.method == Method::PerChannel) {
        // process_loglogistic_per_channel (pipe_to_base = identity)
        const color::Vec3 positive = desaturateNegative(in);
        const color::Vec3 rendering = apply(c.baseToRendering, positive);
        color::Vec3 perChannel{};
        for (int k = 0; k < 3; k++) perChannel[k] = curve(c, rendering[k]);
        const color::Vec3 corrected =
            preserveHueAndEnergy(rendering, perChannel, channelOrder(rendering), c.huePreservation);
        return apply(c.renderingToBase, corrected);
    }
    // process_loglogistic_rgb_ratio
    const color::Vec3 positive = desaturateNegative(in);
    const float luma = mean3f(positive);
    const float mappedLuma = curve(c, luma);
    color::Vec3 pre{};
    if (luma > 1e-9) {
        const float scalingFactor = mappedLuma / luma;
        for (int k = 0; k < 3; k++) pre[k] = scalingFactor * positive[k];
    } else {
        pre = {mappedLuma, mappedLuma, mappedLuma};
    }
    const Order o = channelOrder(pre);
    const float pixelMin = pre[o.min];
    const float pixelMax = pre[o.max];
    const float epsilon = 1e-6f;
    const float borderWhite = (c.whiteTarget - mappedLuma) / (pixelMax - mappedLuma + epsilon);
    const float borderBlack = (c.blackTarget - mappedLuma) / (pixelMin - mappedLuma - epsilon);
    const float border = std::fmin(borderWhite, borderBlack);
    const float chromaVsMapping = (mappedLuma - pixelMin) / (mappedLuma + epsilon);
    const float adjustment = 1.0f / (chromaVsMapping * border + epsilon);
    const float hyperbolicChroma =
        2.0f * chromaVsMapping / (1.0f - chromaVsMapping * chromaVsMapping + epsilon) * adjustment;
    const float hyperbolicZ = std::sqrt(hyperbolicChroma * hyperbolicChroma + 1.0f);
    const float chromaFactor = hyperbolicChroma / (1.0f + hyperbolicZ) * border;
    color::Vec3 out{};
    for (int k = 0; k < 3; k++) out[k] = mappedLuma + chromaFactor * (pre[k] - mappedLuma);
    return out;
}

}  // namespace tonemap::tonemappers::sigmoid
