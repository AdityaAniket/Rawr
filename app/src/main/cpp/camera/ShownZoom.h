#pragma once
// Rawr 17U fork (Minh, Dec 27): the zoom window of a frame: how far in (DigitalZoom.h) and where (LensHandover.h, lensAim).
// The viewfinder, the recording and the meters all take it from here.

#include <algorithm>
#include <array>

#include "camera/DigitalZoom.h"
#include "camera/LensHandover.h"
#include "encoding/LensMetadata.h"
#include "metadata/CameraContextMetadata.h"
#ifdef __ANDROID__
#include <sys/system_properties.h>

#include <cstring>
#endif

namespace rawrcam::camera {

inline bool lensAimWanted() {
#ifdef __ANDROID__
    // `adb shell setprop debug.rawr.lens_aim 0`: every window in the middle, as before. Read once.
    static const bool on = [] {
        char v[PROP_VALUE_MAX]{};
        if (__system_property_get("debug.rawr.lens_aim", v) > 0 && v[0] == '0') return false;
        return __system_property_get("ro.product.device", v) > 0 && std::strcmp(v, "nezha") == 0;
    }();
    return on;
#else
    return false;
#endif
}

// Towards the tele only in video that follows the zoom: there the viewfinder and the recording are both cropped here.
// A photo is cropped as it is saved, about its middle.
[[nodiscard]] inline LensAim aimedZoom(const metadata::CameraContextMetadata* context, float zoom, bool video) {
    if (!video || !context || !videoLiveZoom().load(std::memory_order_relaxed) || !zoomPerLens() || !lensAimWanted() ||
        encoding::lensIsInSensorZoom(context->lensId))  // this fork: a lens of its own, picked by its button
        return LensAim{zoom};
    return lensAim(context->cameraId, zoom);
}
[[nodiscard]] inline LensAim shownZoom(const metadata::CameraContextMetadata* context, ZoomReader reader, bool video) {
    return aimedZoom(context, frameDigitalZoom(context ? context->lensId : std::string(), reader), video);
}
// A lens's first frame, not drawn yet: at the zoom it was given, where drawing it will start. Its last drawn zoom is from
// when it was last in use.
[[nodiscard]] inline LensAim firstShownZoom(const metadata::CameraContextMetadata& context, bool video) {
    return aimedZoom(&context, std::max(1.0f, zoomPerLens() ? digitalZoomAsked(context.lensId) : currentDigitalZoom()), video);
}
// [area] (x0, y0, x1, y1 as shares of the frame) zoomed in.
[[nodiscard]] inline std::array<float, 4> zoomedArea(const std::array<float, 4>& area, const LensAim& aim) {
    if (!(aim.zoom > 1.001f)) return area;
    const float w = area[2] - area[0], h = area[3] - area[1], pw = w / aim.zoom, ph = h / aim.zoom;
    const float x = std::clamp(area[0] + 0.5f * (w - pw) + aim.x, area[0], area[2] - pw);
    const float y = std::clamp(area[1] + 0.5f * (h - ph) + aim.y, area[1], area[3] - ph);
    return {x, y, x + pw, y + ph};
}
// For the GPU's meter; all zero: the whole frame. Not narrower than 1/8, where its samples run out.
[[nodiscard]] inline std::array<float, 4> zoomMeterWindow(LensAim aim) {
    if (!(aim.zoom > 1.03f)) return {};
    aim.zoom = std::min(aim.zoom, 8.0f);
    return zoomedArea({0.0f, 0.0f, 1.0f, 1.0f}, aim);
}

}  // namespace rawrcam::camera
