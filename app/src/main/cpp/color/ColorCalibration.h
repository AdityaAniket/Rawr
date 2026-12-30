#pragma once

#include <string>

#include "color/ColorMath.h"
#include "color/FrameColorTransform.h"
#include "metadata/FrameMetadataSnapshot.h"

namespace rawrcam::color {

// The DNG colour-spec input for a camera calibration. An sRGB placeholder
// forward matrix (no real calibration) counts as absent. The render and the
// white-balance readout both read the calibration through this.
inline math::DngColorSpecInput dngColorSpecInput(const metadata::StaticColorCalibration& c) {
    const auto present = [](const metadata::Matrix3x3& m) -> std::optional<math::Matrix3> {
        return m.valid ? std::optional<math::Matrix3>(m.rowMajor) : std::nullopt;
    };
    const auto forward = [](const metadata::Matrix3x3& m) -> std::optional<math::Matrix3> {
        if (!m.valid || math::isSrgbPlaceholderForwardMatrix(m.rowMajor)) return std::nullopt;
        return m.rowMajor;
    };
    math::DngColorSpecInput in;
    in.colorMatrix1 = present(c.colorTransform1);
    in.colorMatrix2 = present(c.colorTransform2);
    in.cameraCalibration1 = present(c.calibrationTransform1);
    in.cameraCalibration2 = present(c.calibrationTransform2);
    in.forwardMatrix1 = forward(c.forwardMatrix1);
    in.forwardMatrix2 = forward(c.forwardMatrix2);
    in.illuminant1 = c.referenceIlluminant1;
    in.illuminant2 = c.referenceIlluminant2;
    return in;
}

PreviewColorMode parsePreviewColorMode(const std::string& mode);

// Pure interpretation step. It consumes one immutable per-frame metadata
// snapshot and has no access to Camera2, Vulkan, UI, or mutable camera state.
FrameColorTransform deriveFrameColorTransform(const metadata::FrameMetadataSnapshot& frameMetadata,
                                              PreviewColorMode mode);

// Rawr 17U fork: a fixed daylight white in place of the camera's own AWB, from the lens' calibration: the frame's
// neutral point and gains become those of daylight at `kelvin`, so deriveFrameColorTransform and the DNG's AsShotNeutral
// follow. False, the frame as it was, when the calibration can't say.
bool setDaylightWhite(metadata::FrameMetadataSnapshot& frameMetadata, float kelvin);

std::string describe(const FrameColorTransform& state, const metadata::FrameMetadataSnapshot& frameMetadata);

}  // namespace rawrcam::color
