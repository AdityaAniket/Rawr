#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "metadata/CameraContextMetadata.h"

namespace rawrcam::color {

// White-balance readout (AUTO/preset temperature and tint) and its inverse for
// Manual WB. Pure colour maths over plain floats, no Camera2/Vulkan types.
//
// The camera's AWB gives a white as a camera neutral, not a temperature. It is
// translated through the same calibration and DNG colour spec as the render
// (dngColorSpecInput + solveDngColorSpec), then to temperature and tint as the
// DNG SDK does (dng_temperature), so the number describes the picture shown.
// Tint is in the DNG unit: positive = the white lies above the Planckian locus
// (greenish light).
//
// Returns nullopt when the calibration cannot say (no colour matrix); the
// caller falls back to the uncalibrated gains inverse. Temp is clamped to the
// slider range [2000, 10000]; tint to [-50, 50].
std::optional<std::array<int32_t, 2>> estimateWbDisplayTempTint(
    const std::array<float, 3>& cameraNeutral,
    const metadata::StaticColorCalibration& calibration);

// Rawr 17U fork: the inverse, for Manual WB. The camera neutral (RGB, green 1) of the white at [temperatureK]
// and [tint] (same Duv-per-step scale) through the device calibration, so a temperature and tint mean the same
// white on every lens and in every session, whatever the camera's AWB saw first. Nullopt when the calibration
// is incomplete or degenerate.
std::optional<std::array<float, 3>> cameraNeutralForWbTempTint(
    int32_t temperatureK, int32_t tint, const metadata::StaticColorCalibration& calibration);

}  // namespace rawrcam::color
