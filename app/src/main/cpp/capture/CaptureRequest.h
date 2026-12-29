#pragma once
#include "develop/DevelopSettings.h"
#include "encoding/jpeg/JpegCaptureContext.h"
namespace rawrcam::capture {
// Processing intent and encoded artifact metadata have independent owners.
struct JpegCaptureRequest {
    develop::DevelopSettings develop;
    encoding::jpeg::JpegCaptureContext output;
    // Set by a multiframe job that develops its merge as a single frame (not persisted): the chroma denoise's noise ceiling, 0 = none.
    float mergedNoiseCeiling = 0.0f;
};
}  // namespace rawrcam::capture
