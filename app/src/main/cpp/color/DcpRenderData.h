#pragma once
#include "color/DcpProfile.h"
namespace rawrcam::color {
// Packed float storage consumed by the GPU DCP stage. Offsets count floats.
// toneCurve false: leave the profile's tone curve out (the look engine renders the tone curve itself).
std::vector<float> dcpRenderData(const DcpProfile& profile, bool toneCurve = true);
}  // namespace rawrcam::color
