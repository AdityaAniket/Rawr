#pragma once

#include <atomic>

namespace rawrcam::camera {

// Settings > Capture > Lens switch (LensSwitchSettings.kt): 0 classic, 1 seamless. Read at each switch and start.
inline std::atomic<int>& lensSwitchModeSetting() {
    static std::atomic<int> mode{1};
    return mode;
}

}  // namespace rawrcam::camera
