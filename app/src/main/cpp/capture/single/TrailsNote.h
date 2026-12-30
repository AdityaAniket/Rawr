#pragma once
// Rawr 17U fork: what a STAR TRAILS photo's EXIF description says in place of "Single frame" (ASCII, as EXIF wants).
#include <cstdint>
#include <cstdio>
#include <string>

#include "metadata/SourceFrames.h"

namespace rawrcam::capture {

// `used` frames in the picture, `leftOut` as smeared; `wallS` from the first frame's start to the last one's end.
inline std::string trailsNote(uint32_t used, uint32_t leftOut, double frameS, double wallS) {
    char count[48], total[32] = "";
    if (leftOut) std::snprintf(count, sizeof count, "%u of %u", used, used + leftOut);
    else std::snprintf(count, sizeof count, "%u", used);
    if (wallS >= 60.0) std::snprintf(total, sizeof total, ", %.1f min", wallS / 60.0);
    else if (wallS > 0) std::snprintf(total, sizeof total, ", %.0f s", wallS);
    return std::string("Star trails: ") + count + (used + leftOut == 1 ? " frame x " : " frames x ") +
           metadata::frameTimeText(frameS) + total;
}

}  // namespace rawrcam::capture
