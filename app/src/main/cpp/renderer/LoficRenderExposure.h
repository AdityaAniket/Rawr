#pragma once

#include "color/AutoKeyExposure.h"

namespace rawrcam::renderer {

// The tonemapper accepts at most 64x AE gain. Meter at the full LOFIC exposure
// and move the curve anchors back into the shader's pre-exposure coordinates.
inline tonemap::AdaptiveToneParams loficAutoKey(float keyEv, float highEv, float gain, float extraEv,
                                                const color::AutoKeyPolicy& policy) {
    auto curve = color::autoKeyCurve(keyEv, highEv, gain * std::exp2(extraEv), policy);
    curve.keyEv -= extraEv;
    curve.highlightEv -= extraEv;
    return curve;
}

}  // namespace rawrcam::renderer
