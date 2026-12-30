#pragma once
#include <cmath>

namespace rawrcam::camera {

// Rawr 17U fork (Paulo's photos, Dec 29): a merged photo pressed in the first moments of a lens. Its ring had no frame yet,
// so it was one frame instead of 25, and Rawr AE still stood at the last lens's level: 1x right after the 2x in-sensor zoom came
// out much darker. The press waits until the lens has some frames and its meter has arrived, kMostMs at most.
struct FreshLensWait {
    static constexpr double kFramesMs = 350.0;  // about ten frames at 30 fps
    static constexpr double kMostMs = 1000.0;
    static constexpr double kArrivedEv = 0.1;

    // [lensAgeMs]: since the lens's first frame was metered; negative while it has not come.
    static constexpr bool waits(double lensAgeMs, double pressedMs, bool settled, double pendingEv) {
        if (pressedMs >= kMostMs) return false;
        if (lensAgeMs < kFramesMs) return true;
        const double off = pendingEv < 0.0 ? -pendingEv : pendingEv;
        return lensAgeMs < kMostMs && (!settled || off > kArrivedEv);
    }
};

static_assert(FreshLensWait::waits(-1.0, 0.0, true, 0.0));       // no frame yet
static_assert(FreshLensWait::waits(3.0, 0.0, true, 0.0));        // the photo of 09:08:45: "settled" before anything was measured
static_assert(FreshLensWait::waits(500.0, 200.0, false, 0.3));   // still on its way
static_assert(!FreshLensWait::waits(500.0, 200.0, true, 0.05));  // arrived
static_assert(!FreshLensWait::waits(-1.0, 1000.0, true, 0.0));   // never longer than this
static_assert(!FreshLensWait::waits(5000.0, 0.0, false, 0.8));   // a lens in use for a while: as before

}  // namespace rawrcam::camera
