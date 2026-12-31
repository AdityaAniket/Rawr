#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>

#include "imaging/RawSnapshot.h"
#include "metadata/CameraContextMetadata.h"

namespace rawrcam::capture::multiframe {

// A Rexolution DNG holds a finer grid than the sensor's. Moves the sensor geometry travelling with the frame (active arrays,
// edges to drop) from the rawWidth x rawHeight grid onto the frame's own, rounded inward to whole 2 x 2 cells, so the
// writer places it like a sensor frame. Returns false where the RAW is not the sensor's whole pixel array: the frame is
// then its own geometry (DngCaptureContext::reconstructedGeometry).
inline bool refineSensorGeometry(imaging::RawSnapshot& frame, std::uint32_t rawWidth, std::uint32_t rawHeight) {
    if (!frame.metadata.cameraContext || !rawWidth || !rawHeight) return false;
    const double sx = double(frame.width) / rawWidth, sy = double(frame.height) / rawHeight;
    const auto up = [](double v) { return std::int32_t(std::ceil(v / 2.0 - 1e-6)) * 2; };
    const auto down = [](double v) { return std::int32_t(std::floor(v / 2.0 + 1e-6)) * 2; };
    auto context = std::make_shared<metadata::CameraContextMetadata>(*frame.metadata.cameraContext);
    context->cropLeft = std::uint32_t(up(context->cropLeft * sx));
    context->cropRight = std::uint32_t(up(context->cropRight * sx));
    context->cropTop = std::uint32_t(up(context->cropTop * sy));
    context->cropBottom = std::uint32_t(up(context->cropBottom * sy));
    auto& g = context->geometry;
    const bool whole = g.pixelArrayWidth == rawWidth && g.pixelArrayHeight == rawHeight;
    if (whole) {
        const auto scale = [&](metadata::RectI& r) {
            if (!metadata::validRect(r)) return;
            r.left = up(std::max(r.left, 0) * sx);
            r.top = up(std::max(r.top, 0) * sy);
            r.right = std::min(down(r.right * sx), std::int32_t(frame.width));
            r.bottom = std::min(down(r.bottom * sy), std::int32_t(frame.height));
        };
        scale(g.preCorrectionActiveArray);
        scale(g.activeArray);
        scale(frame.metadata.scalerCropRegion);  // in the active array's pixels
        g.pixelArrayWidth = frame.width;
        g.pixelArrayHeight = frame.height;
    }
    g.rawBufferWidth = frame.width;
    g.rawBufferHeight = frame.height;
    frame.metadata.cameraContext = std::move(context);
    return whole;
}

}  // namespace rawrcam::capture::multiframe
