// Rawr 17U fork: from apos-fandango's rawr-xiaomi14u (main 656564fe, commit 047fdeee).
#pragma once
// X14U exposure bracket preview (Dec 13, Oleg Seknin's point: see how the darkest and brightest frames look): while
// the user holds a frame on the bracket ruler, the viewfinder runs that frame's exposure (the camera's viewfinder
// hold, NativeCameraController::setBracketViewfinder) and its render gain stays where it was at the press, so the
// picture shows the frame darker or brighter instead of being brought back to the meter's brightness. NaN = off.
#include <atomic>
#include <cmath>

namespace x14u {

inline std::atomic<float>& bracketPreviewEv() {
    static std::atomic<float> value{NAN};
    return value;
}

}  // namespace x14u
