#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string_view>

namespace rawrcam::camera {

// Rawr 17U fork (Paulo, Dec 25): over a turquoise sea the 17 Ultra's Auto white balance asks for more red than sunlight
// does, and the clouds and the wet sand come out pink: 2.76 and 2.78 on the 1x, where 22 other photos in the sun had
// 2.10 to 2.44. In strong light Auto's red gain stops at the lens's own sunlight value. In weaker light it is left
// alone: shade and closed clouds do need more red.
struct SunlightWhiteBalance {
    float redMost = 0.0f;  // 0: not a lens this was measured on
    float aperture = 0.0f;
};
inline SunlightWhiteBalance sunlightWhiteBalance(std::string_view cameraId) {
    if (cameraId == "2") return {2.42f, 1.67f};  // 1x
    if (cameraId == "4") return {2.10f, 2.39f};  // tele: 1.98 in the morning's sun; 2.02 on the sea looked cold
    return {};
}

// How much of the ceiling applies, 0..1, by the light the exposure stands for (EV at ISO 100).
inline float sunlightWeight(int64_t exposureTimeNs, int32_t sensitivity, float aperture) {
    if (exposureTimeNs <= 0 || sensitivity <= 0 || !(aperture > 0.0f)) return 0.0f;
    const double ev = std::log2(double(aperture) * aperture * 100.0 / (double(exposureTimeNs) * 1.0e-9 * sensitivity));
    return float(std::clamp(ev - 13.2, 0.0, 1.0));
}

// Red down to the ceiling, blue up a little with it, as between a bluer and a sunnier daylight. gains: R, G, G, B.
// Returns true when it changed them; a second pass over its own result changes nothing.
inline bool limitSunlightRed(std::array<float, 4>& gains, const SunlightWhiteBalance& lens, float weight) {
    if (!(lens.redMost > 0.0f) || !(weight > 0.0f) || !std::isfinite(gains[0]) || !std::isfinite(gains[3])) return false;
    const float green = 0.5f * (gains[1] + gains[2]);
    if (!(green > 0.0f)) return false;
    const float over = gains[0] / green - lens.redMost;
    if (!(over > 0.0f)) return false;
    constexpr float kBluePerRed = 0.13f;
    gains[0] -= over * weight * green;
    gains[3] += over * weight * kBluePerRed * green;
    return true;
}
}  // namespace rawrcam::camera
