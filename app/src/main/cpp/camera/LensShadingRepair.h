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
    // 0 and 1: the lenses that see the whole field of the 1x and of the tele. 2 and 3: their in-sensor zooms, which see its middle
    // half (Dec 28: the 1x ISZ came flat by day too, gains up to 1.12 with a patchy tint, sand yellower than on the 1x next to it;
    // its normal maps reach 1.6 to 1.9, as the middle half of the 1x's does). Not LOFIC, which was not measured.
    static int slot(std::string_view cameraId, std::string_view lensId) {
        if (cameraId == "2")
            for (std::string_view id : {"1x Normal", "1x DCG", "1x 50MP", "1x 50MP Q", "1x 50>25 Q", "1x 50>25"})
                if (lensId == id) return 0;
        if (cameraId == "2" && lensId == "1x ISZ") return 2;
        if (cameraId == "4" && (lensId == "Tele ISZ" || lensId == "Tele ISZ Zoom")) return 3;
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
        if (slot < 0 || slot > 3 || width != 17 || height != 13 || map.size() != kSize) return 0.0f;
        const float day = daylight(exposureTimeNs, sensitivity);
        if (day <= 0.0f) return 0.0f;
        float top = 0.0f;
        for (const float v : map) {
            if (!std::isfinite(v) || v <= 0.0f) return 0.0f;
            top = std::max(top, v);
        }
        const auto& whole = (slot & 1) == 0 ? kDaylightShading1x : kDaylightShadingTele;
        static const std::array<std::array<float, kSize>, 2> halves{middleHalf(kDaylightShading1x), middleHalf(kDaylightShadingTele)};
        const float* builtIn = slot < 2 ? whole.data() : halves[size_t(slot - 2)].data();
        const float builtInTop = *std::max_element(builtIn, builtIn + kSize);
        // The map's vignetting against a daylight one: flat maps 0.02 to 0.2, real ones 0.34 and up.
        const float strength = (top - 1.0f) / (builtInTop - 1.0f);
        auto& last = last_[size_t(slot)];
        if (strength >= 0.7f && day >= 1.0f) {
            last = map;
            return 0.0f;
        }
        const float weight = day * std::clamp((0.3f - strength) / 0.1f, 0.0f, 1.0f);
        if (weight <= 0.0f) return 0.0f;
        const float* normal = last.empty() ? builtIn : last.data();
        for (size_t i = 0; i < kSize; ++i) map[i] += (normal[i] - map[i]) * weight;
        return weight;
    }
    [[nodiscard]] bool hasLast(int slot) const { return slot >= 0 && slot < 4 && !last_[size_t(slot)].empty(); }

   private:
    static constexpr size_t kSize = 17u * 13u * 4u;
    // The map over the middle half of the field, at the same 17 x 13 points.
    template <typename Map>
    static std::array<float, kSize> middleHalf(const Map& map) {
        std::array<float, kSize> out{};
        for (size_t y = 0; y < 13u; ++y)
            for (size_t x = 0; x < 17u; ++x)
                for (size_t c = 0; c < 4u; ++c) {
                    const size_t x0 = 4u + x / 2u, y0 = 3u + y / 2u, x1 = x0 + x % 2u, y1 = y0 + y % 2u;
                    const auto at = [&](size_t py, size_t px) { return map[(py * 17u + px) * 4u + c]; };
                    out[(y * 17u + x) * 4u + c] = 0.25f * (at(y0, x0) + at(y0, x1) + at(y1, x0) + at(y1, x1));
                }
        return out;
    }
    static constexpr double kDayMsIso = 150.0;  // 3 ms at ISO 50; gone at 12 ms at ISO 50
    std::array<std::vector<float>, 4> last_;
};
}  // namespace rawrcam::camera
