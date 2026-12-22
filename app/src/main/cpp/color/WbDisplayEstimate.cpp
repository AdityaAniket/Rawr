#include "color/WbDisplayEstimate.h"

#include <algorithm>
#include <cmath>

#include "color/ColorCalibration.h"
#include "color/ColorMath.h"

namespace rawrcam::color {
namespace {

constexpr int32_t kTempMinK = 2000;
constexpr int32_t kTempMaxK = 10000;
constexpr int32_t kTintMin = -50;
constexpr int32_t kTintMax = 50;

}  // namespace

std::optional<std::array<int32_t, 2>> estimateWbDisplayTempTint(
    const std::array<float, 3>& cameraNeutral,
    const metadata::StaticColorCalibration& calibration) {
    const auto spec = math::solveDngColorSpec(dngColorSpecInput(calibration),
                                              {cameraNeutral[0], cameraNeutral[1], cameraNeutral[2]});
    if (!spec) return std::nullopt;
    const auto tt = math::dngTemperatureTint(spec->white);
    if (!tt || !(tt->temperatureKelvin > 0.0f) || !std::isfinite(tt->temperatureKelvin) || !std::isfinite(tt->tint))
        return std::nullopt;
    return std::array<int32_t, 2>{
        std::clamp(static_cast<int32_t>(std::lround(tt->temperatureKelvin)), kTempMinK, kTempMaxK),
        std::clamp(static_cast<int32_t>(std::lround(tt->tint)), kTintMin, kTintMax)};
}

std::optional<std::array<float, 3>> cameraNeutralForWbTempTint(
    int32_t temperatureK, int32_t tint, const metadata::StaticColorCalibration& calibration) {
    const math::Xy white = math::xyFromDngTemperatureTint(static_cast<float>(std::clamp(temperatureK, kTempMinK, kTempMaxK)),
                                                          static_cast<float>(std::clamp(tint, kTintMin, kTintMax)));
    const auto neutral = math::dngCameraNeutralForWhite(dngColorSpecInput(calibration), white);
    if (!neutral) return std::nullopt;
    std::array<float, 3> out{(*neutral)[0], (*neutral)[1], (*neutral)[2]};
    for (float v : out)
        if (!std::isfinite(v) || v <= 1.0e-4f) return std::nullopt;
    return out;
}

}  // namespace rawrcam::color
