#pragma once

// Rawr 17U fork (Dec 25): FirstFrameMeter.h's reading of a camera buffer. About 24,000 quads, once per lens switch.

#include <android/hardware_buffer.h>
#include <media/NdkImage.h>
#include <unistd.h>

#include <optional>

#include "camera/logical/FirstFrameMeter.h"
#include "imaging/Raw16CpuSnapshot.h"

namespace rawrcam::camera {

// `in` without its RAW. Nothing where the buffer is not RAW16 or the CPU may not read it: the GPU's meter answers then.
inline std::optional<FirstFrameStats> readFirstFrame(AImage* image, AHardwareBuffer* ahb, int acquireFenceFd,
                                                     FirstFrameInput in) {
    if (!image || !ahb) return std::nullopt;
    AHardwareBuffer_Desc desc{};
    AHardwareBuffer_describe(ahb, &desc);
    const auto format = rawrcam::imaging::rawPixelFormatOf(image);
    int32_t stride = 0;
    if (!format || *format != rawrcam::imaging::RawPixelFormat::Raw16 ||
        !(desc.usage & AHARDWAREBUFFER_USAGE_CPU_READ_MASK) ||
        AImage_getPlaneRowStride(image, 0, &stride) != AMEDIA_OK || stride <= 0)
        return std::nullopt;
    const int fence = acquireFenceFd >= 0 ? dup(acquireFenceFd) : -1;
    if (acquireFenceFd >= 0 && fence < 0) return std::nullopt;
    void* address = nullptr;
    if (AHardwareBuffer_lock(ahb, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, fence, nullptr, &address) != 0 || !address)
        return std::nullopt;
    in.base = static_cast<const uint8_t*>(address);
    in.rowBytes = size_t(stride);
    in.width = desc.width;
    in.height = desc.height;
    const auto stats = meterFirstFrame(in);
    int releaseFence = -1;
    const int unlocked = AHardwareBuffer_unlock(ahb, &releaseFence);
    if (releaseFence >= 0) close(releaseFence);
    if (unlocked != 0 || stats.data.sampleCount == 0) return std::nullopt;
    return stats;
}

}  // namespace rawrcam::camera
