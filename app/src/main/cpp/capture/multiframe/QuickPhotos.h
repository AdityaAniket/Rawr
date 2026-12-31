#pragma once
// Rawr 17U fork (Dec 31): quick photos in a row. The ring has 33 places, a photo of 25 frames leaves 8, and a second one 0.3 s
// later took those too: with none left to fill, the third and later ones found nothing recent and were single frames (4 of 6
// presses, Dec 30). While earlier photos hold frames, a new one leaves some places free for the frames to come.
// Worked out with the 17U's times (backup 0.036 s a frame, merge 0.65 s) for presses 0.2 to 1.3 s apart at 15 to 30 fps:
// single frames in 8 of 624 presses, 225 before; the second photo keeps as many frames as before (16 on average).
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <vector>

#include "rawr/zsl_ring/RawImageRing.h"

namespace rawrcam::capture::multiframe {

constexpr std::size_t kQuickPhotosKeep = 5;   // three are always on their way to the ring
constexpr std::size_t kQuickPhotosOwn = 2;    // frames of its own moment that a photo never gives back
// Longer exposures than this are NIGHT's or a dark scene's: their few frames are all wanted.
constexpr std::int64_t kQuickPhotosMaxExposureNs = 100'000'000;

// `adb shell setprop debug.rawr.quick_photos 0`: as before, for comparison; other values: places kept free.
inline std::size_t quickPhotosKeep() noexcept {
#ifdef __ANDROID__
    char value[PROP_VALUE_MAX] = {};
    if (__system_property_get("debug.rawr.quick_photos", value) > 0)
        return std::size_t(std::clamp(std::atoi(value), 0, 12));
#endif
    return kQuickPhotosKeep;
}

// `refs`: the frames of the new photo, oldest first, all pinned by `snapshot`. Gives back the oldest ones that no other
// photo holds until `keep` of the ring's `places` are free. Does nothing where no other photo holds a frame.
inline void keepPlacesFree(rawr::zsl_ring::RawImageRing& ring, std::size_t places,
                           rawr::zsl_ring::RawImageRing::Snapshot& snapshot, std::vector<rawr::zsl_ring::RawImageRef>& refs,
                           std::size_t keep) {
    std::size_t own = 0;
    for (const auto& ref : refs) own += ring.shared(ref.frameId) ? 0u : 1u;
    std::size_t unheld = ring.unheld();
    if (own == refs.size() && places - unheld == own) return;  // the only photo
    for (auto it = refs.begin(); it != refs.end() && unheld < keep && own > kQuickPhotosOwn;) {
        if (ring.shared(it->frameId)) {
            ++it;
            continue;
        }
        snapshot.release(it->frameId);
        it = refs.erase(it);
        --own;
        ++unheld;
    }
}

}  // namespace rawrcam::capture::multiframe
