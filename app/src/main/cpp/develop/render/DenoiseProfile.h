#pragma once

#include <algorithm>
#include <cmath>
#include <cstring>
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

#include "metadata/FrameMetadataSnapshot.h"
#include "raw_denoise/DenoisePipeline.hpp"

namespace rawrcam::develop::rendered {

inline bool isHonor200ProDevice() {
    static const bool matched = []() {
#ifdef __ANDROID__
        char model[PROP_VALUE_MAX] = {};
        if (__system_property_get("ro.product.model", model) > 0 && std::strncmp(model, "ELP-", 4) == 0)
            return true;
        char vmodel[PROP_VALUE_MAX] = {};
        if (__system_property_get("ro.product.vendor.model", vmodel) > 0 && std::strncmp(vmodel, "ELP-", 4) == 0)
            return true;
#endif
        return false;
    }();
    return matched;
}

inline bool resolveHonor200ProNoise(const metadata::FrameMetadataSnapshot& metadata, float& a, float& b) {
    if (!metadata.cameraContext || metadata.sensitivity <= 0 || !isHonor200ProDevice()) return false;
    const auto& lensId = metadata.cameraContext->lensId;
    const auto& camId = metadata.cameraContext->cameraId;
    const double sens = static_cast<double>(metadata.sensitivity);
    double A = 0.0, B = 0.0, C = 0.0, D = 0.0, maxAnalogIso = 0.0;
    if (lensId == "1x" || camId == "0") {
        // Calibrated OV50H green-channel (Gr/Gb average) noise model (normalized DNG domain).
        A = (6.640818498339943e-07 + 6.654874799105125e-07) * 0.5;
        B = (5.210866351377576e-06 + 5.112826825025009e-06) * 0.5;
        C = (7.093878701427093e-13 + 7.023025543281717e-13) * 0.5;
        D = (5.368101438273163e-07 + 5.243077153246488e-07) * 0.5;
        maxAnalogIso = 3200.0;
    } else if (lensId == "2.5x" || camId == "3") {
        // Calibrated IMX858 green-channel (Gr/Gb average) noise model for 2.5x telephoto.
        A = (2.2272086614621403e-06 + 2.216472775671022e-06) * 0.5;
        B = (1.8895493529814975e-05 + 2.006156735407995e-05) * 0.5;
        C = (1.4403901187835366e-11 + 1.5304010781493375e-11) * 0.5;
        D = (1.4814631104464933e-08 + -2.331983540368266e-09) * 0.5;
        maxAnalogIso = 1118.0;
    } else {
        return false;
    }
    const double digitalGain = std::max(1.0, sens / maxAnalogIso);
    const double sNorm = std::max(0.0, A * sens + B);
    const double oNorm = std::max(0.0, C * sens * sens + D * digitalGain * digitalGain);
    a = static_cast<float>(sNorm);
    b = static_cast<float>(oNorm);
    return std::isfinite(a) && std::isfinite(b);
}

// Resolves the profiled-denoise noise model from a frame snapshot: green S,O
// from SENSOR_NOISE_PROFILE (CFA-aware channel pick, row-major 2x2 order)
// mapped with the demosaic normalization (physical-RGGB black + effective
// white, the same values Rcd/Vng still processors normalize with). Returns
// false (a/b untouched) when the profile is missing or invalid — callers
// force strength 0 instead of hallucinating a model.
inline bool resolveDenoiseNoise(const metadata::FrameMetadataSnapshot& metadata, float& a, float& b) {
    if (resolveHonor200ProNoise(metadata, a, b)) return true;
    if (!metadata.cameraContext) return false;
    const float black = (metadata.blackLevelPhysicalRggb[1] + metadata.blackLevelPhysicalRggb[2]) * 0.5f;
    return raw_denoise::GreenNoiseToNormalized(metadata.sensorNoiseProfile.data(), metadata.sensorNoiseProfile.size(),
                                               metadata.cameraContext->rawPreviewCfa, black,
                                               metadata.effectiveWhiteLevel, a, b);
}

}  // namespace rawrcam::develop::rendered
