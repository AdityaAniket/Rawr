#include "capture/single/AutoTrigger.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include <android/hardware_buffer.h>
#include <android/log.h>
#include <media/NdkImage.h>
#include <unistd.h>

#include "imaging/Raw16CpuSnapshot.h"
#include "imaging/RawPixelSource.h"

#define AT_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "RawrCamNative", __VA_ARGS__)

namespace rawrcam::capture {

AutoTrigger& AutoTrigger::instance() {
    static AutoTrigger trigger;
    return trigger;
}

void AutoTrigger::arm(int mode, int sensitivity) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto m = mode == 2 ? AutoTriggerDetector::Mode::Lightning
                             : (mode == 1 ? AutoTriggerDetector::Mode::Motion : AutoTriggerDetector::Mode::Off);
    detector_.configure(m, sensitivity);
    armed_.store(m != AutoTriggerDetector::Mode::Off, std::memory_order_relaxed);
    mode_.store(mode, std::memory_order_relaxed);
    lightningAnchorNs_.store(0, std::memory_order_relaxed);
    AT_LOGI("AUTO_TRIGGER_ARM mode=%d sensitivity=%d", mode, sensitivity);
}

std::uint64_t AutoTrigger::takeLightningAnchor(std::uint64_t newestFrameNs) noexcept {
    const std::uint64_t anchor = lightningAnchorNs_.exchange(0, std::memory_order_acq_rel);
    if (anchor == 0) return 0;
    if (newestFrameNs > anchor && newestFrameNs - anchor > 2'000'000'000ull) return 0;
    return anchor;
}

void AutoTrigger::disarm() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (armed_.exchange(false, std::memory_order_relaxed)) AT_LOGI("AUTO_TRIGGER_DISARM");
    detector_.configure(AutoTriggerDetector::Mode::Off, 1);
}

void AutoTrigger::observeFrame(AImage* image, AHardwareBuffer* ahb, int acquireFenceFd, float black, float white,
                               std::int64_t exposureTimeNs, std::int32_t sensitivity, std::uint64_t timestampNs) {
    if (!armed() || exposureTimeNs <= 0 || sensitivity <= 0) return;
    const auto grid = sampleAutoTriggerGrid(image, ahb, acquireFenceFd, black);
    if (!grid) return;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!armed()) return;
    const auto r = detector_.observe(*grid, double(exposureTimeNs) * double(sensitivity), white - black, timestampNs);
    if (r.fired) {
        if (mode_.load(std::memory_order_relaxed) == 2) lightningAnchorNs_.store(timestampNs, std::memory_order_release);
        count_.fetch_add(1, std::memory_order_relaxed);
        char cells[160];
        int at = 0;
        for (int k = 0; k < r.listed && at < int(sizeof(cells)) - 24; ++k)
            at += std::snprintf(cells + at, sizeof(cells) - at, "%s%d,%d:%.2f/%.2f", k ? " " : "", r.cell[k] / 16,
                                r.cell[k] % 16, r.cellEv[k], r.cellWander[k]);
        cells[at] = 0;
        AT_LOGI("AUTO_TRIGGER_CELLS row,col:changeEv/wanderEv %s", cells);
        AT_LOGI("AUTO_TRIGGER_FIRE changedCells=%d usable=%d maxCellEv=%.2f frameEv=%.2f exposureNs=%lld iso=%d ts=%llu",
                r.changedCells, r.usableCells, r.maxCellEv, r.frameEv, (long long)exposureTimeNs, sensitivity,
                (unsigned long long)timestampNs);
    } else if (timestampNs - lastStatsLogNs_ >= 1'000'000'000ull) {
        lastStatsLogNs_ = timestampNs;
        AT_LOGI("AUTO_TRIGGER_STATS changedCells=%d usable=%d maxCellEv=%.2f frameEv=%.2f", r.changedCells,
                r.usableCells, r.maxCellEv,
                r.frameEv);
    }
}

std::optional<AutoTriggerDetector::Grid> sampleAutoTriggerGrid(AImage* image, AHardwareBuffer* ahb,
                                                               int acquireFenceFd, float black) {
    if (!image || !ahb) return std::nullopt;
    AHardwareBuffer_Desc desc{};
    AHardwareBuffer_describe(ahb, &desc);
    const auto format = rawrcam::imaging::rawPixelFormatOf(image);
    int32_t stride = 0;
    if (!format || !(desc.usage & AHARDWAREBUFFER_USAGE_CPU_READ_MASK) ||
        AImage_getPlaneRowStride(image, 0, &stride) != AMEDIA_OK || stride <= 0 || desc.width < 64 ||
        desc.height < 64)
        return std::nullopt;
    const int fence = acquireFenceFd >= 0 ? dup(acquireFenceFd) : -1;
    if (acquireFenceFd >= 0 && fence < 0) return std::nullopt;
    void* address = nullptr;
    if (AHardwareBuffer_lock(ahb, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, fence, nullptr, &address) != 0 || !address)
        return std::nullopt;
    const rawrcam::imaging::RawPixelSource source{static_cast<const uint8_t*>(address), *format, desc.width,
                                                  desc.height, static_cast<size_t>(stride)};
    AutoTriggerDetector::Grid grid{};
    constexpr int kSteps = 6;  // 6 x 6 Bayer quads a cell
    const uint32_t cellW = desc.width / AutoTriggerDetector::kCols;
    const uint32_t cellH = desc.height / AutoTriggerDetector::kRows;
    for (int cy = 0; cy < AutoTriggerDetector::kRows; ++cy) {
        for (int cx = 0; cx < AutoTriggerDetector::kCols; ++cx) {
            double sum = 0.0;
            for (int sy = 0; sy < kSteps; ++sy) {
                const uint32_t y = (cy * cellH + (2u * sy + 1u) * cellH / (2u * kSteps)) & ~1u;
                for (int sx = 0; sx < kSteps; ++sx) {
                    const uint32_t x = (cx * cellW + (2u * sx + 1u) * cellW / (2u * kSteps)) & ~1u;
                    sum += double(rawrcam::imaging::readRawPixel(source, x, y)) +
                           rawrcam::imaging::readRawPixel(source, x + 1, y) +
                           rawrcam::imaging::readRawPixel(source, x, y + 1) +
                           rawrcam::imaging::readRawPixel(source, x + 1, y + 1);
                }
            }
            grid[cy * AutoTriggerDetector::kCols + cx] =
                std::max(0.0f, float(sum / (4.0 * kSteps * kSteps)) - black);
        }
    }
    int releaseFence = -1;
    const int unlocked = AHardwareBuffer_unlock(ahb, &releaseFence);
    if (releaseFence >= 0) close(releaseFence);
    if (unlocked != 0) return std::nullopt;
    return grid;
}

}  // namespace rawrcam::capture
