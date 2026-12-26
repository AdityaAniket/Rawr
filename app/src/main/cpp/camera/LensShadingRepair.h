#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string_view>
#include <vector>

#include "camera/LensShadingDaylight.h"

namespace rawrcam::camera {

// Rawr 17U fork (Dec 25): now and then the 17 Ultra's camera reports a lens shading map with no vignetting in it
// (gains up to 1.08 to 1.27 on the 1x, where a daylight map reaches 4.3 to 5.9), while the RAW falls off to its corners
// as always: the photo comes out with dark corners, and darker than the next one. The two kinds are far apart, and the
// flat one does not have the shape of the other. By day such a map gives way to the last normal one the camera sent for
// that lens, or to the one in LensShadingDaylight.h. In the dark the camera's own map stays, whatever it is.
class LensShadingRepair {
   public:
    // The lenses that see the whole field of the 1x and of the tele. Not ISZ, a crop with a flatter map of its own,
    // and not LOFIC, which was not measured.
    static int slot(std::string_view cameraId, std::string_view lensId) {
        if (cameraId == "2")
            for (std::string_view id : {"1x Normal", "1x DCG", "1x 50MP", "1x 50MP Q", "1x 50>25 Q", "1x 50>25"})
                if (lensId == id) return 0;
        if (cameraId == "4")
            for (std::string_view id : {"Tele Normal", "Tele DCG", "Tele 50MP", "Tele 50MP Q", "Tele 50>25 Q",
                                        "Tele 200>50", "Tele 200>25", "Tele 200 SF"})
                if (lensId == id) return 1;
        return -1;
    }

    // 1 by day, 0 in the dark, by the exposure taken (shutter x ISO), with a ramp between so that nothing jumps.
    static float daylight(int64_t exposureTimeNs, int32_t sensitivity) {
        if (exposureTimeNs <= 0 || sensitivity <= 0) return 0.0f;
        const double msIso = double(exposureTimeNs) * 1.0e-6 * sensitivity;
        return float(std::clamp(1.0 - std::log2(msIso / kDayMsIso) / 2.0, 0.0, 1.0));
    }

    // How much of [map] is put right: 0 leaves it as it came.
    float apply(int slot, std::vector<float>& map, uint32_t width, uint32_t height, int64_t exposureTimeNs,
                int32_t sensitivity) {
        if (slot < 0 || slot > 1 || width != 17 || height != 13 || map.size() != kSize) return 0.0f;
        const float day = daylight(exposureTimeNs, sensitivity);
        if (day <= 0.0f) return 0.0f;
        float top = 0.0f;
        for (const float v : map) {
            if (!std::isfinite(v) || v <= 0.0f) return 0.0f;
            top = std::max(top, v);
        }
        const auto& builtIn = slot == 0 ? kDaylightShading1x : kDaylightShadingTele;
        const float builtInTop = *std::max_element(builtIn.begin(), builtIn.end());
        // The map's vignetting against a daylight one: flat maps 0.02 to 0.2, real ones 0.34 and up.
        const float strength = (top - 1.0f) / (builtInTop - 1.0f);
        auto& last = last_[size_t(slot)];
        if (strength >= 0.7f && day >= 1.0f) {
            last = map;
            return 0.0f;
        }
        const float weight = day * std::clamp((0.3f - strength) / 0.1f, 0.0f, 1.0f);
        if (weight <= 0.0f) return 0.0f;
        const float* normal = last.empty() ? builtIn.data() : last.data();
        for (size_t i = 0; i < kSize; ++i) map[i] += (normal[i] - map[i]) * weight;
        return weight;
    }
    [[nodiscard]] bool hasLast(int slot) const { return slot >= 0 && slot < 2 && !last_[size_t(slot)].empty(); }

   private:
    static constexpr size_t kSize = 17u * 13u * 4u;
    static constexpr double kDayMsIso = 150.0;  // 3 ms at ISO 50; gone at 12 ms at ISO 50
    std::array<std::vector<float>, 2> last_;
};
}  // namespace rawrcam::camera
