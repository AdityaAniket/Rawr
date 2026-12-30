#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "metadata/CameraContextMetadata.h"
#include "video_pipeline/VideoCrop.h"

namespace rawrcam::video {
// Image area of a camera context for video framing. Above 30 fps the sensor
// mode can pad more edges (lens profile image.cropEdgesHighFps).
inline VideoKeptArea contextKeptArea(uint32_t rawWidth, uint32_t rawHeight,
                                     const metadata::CameraContextMetadata& m, bool highFps) {
    return videoKeptArea(rawWidth, rawHeight, highFps ? std::max(m.cropLeft, m.highFpsCropLeft) : m.cropLeft,
                         highFps ? std::max(m.cropTop, m.highFpsCropTop) : m.cropTop,
                         highFps ? std::max(m.cropRight, m.highFpsCropRight) : m.cropRight,
                         highFps ? std::max(m.cropBottom, m.highFpsCropBottom) : m.cropBottom);
}

// Rawr 17U fork: the kept area for the viewfinder's light meter, as shares of the frame (x0, y0, x1, y1), all zero when it is
// the whole frame. Rounded inwards to the meter's 1/255 steps (which
// itself rounds outwards, hence the quarter step), so no padded row is read.
inline std::array<float, 4> keptMeterArea(uint32_t rawWidth, uint32_t rawHeight, const VideoKeptArea& kept) {
    if (!kept.valid() || !rawWidth || !rawHeight || (kept.width >= rawWidth && kept.height >= rawHeight)) return {};
    const auto up = [](uint32_t at, uint32_t size) { return at ? (std::ceil(255.0f * float(at) / float(size)) + 0.25f) / 255.0f : 0.0f; };
    const auto down = [](uint32_t at, uint32_t size) {
        return at < size ? (std::floor(255.0f * float(at) / float(size)) - 0.25f) / 255.0f : 1.0f;
    };
    return {up(kept.x, rawWidth), up(kept.y, rawHeight), down(kept.x + kept.width, rawWidth),
            down(kept.y + kept.height, rawHeight)};
}
}  // namespace rawrcam::video
