// Rawr 17U fork: copied whole from apos-fandango's Rawr X14U (rawr-xiaomi14u dae05a19, Dec 18).
#include "capture/single/TrailsSession.h"

#include <android/log.h>
#include <sys/system_properties.h>
#include <cstdlib>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#include "capture/single/TrailsNote.h"
#include "color/ColorCalibration.h"
#include "rawr/astro_stack/Trails.h"

#define TRAILS_LOG(...) __android_log_print(ANDROID_LOG_INFO, "RawrTrails", __VA_ARGS__)

namespace rawrcam::capture {

namespace {
// Camera2 CFA (RGGB=0, GRBG=1, GBRG=2, BGGR=3): for each 2x2 position (y & 1) * 2 + (x & 1), its index in the
// physical R, Gr, Gb, B order of black levels and gains, and its colour (0 red, 1 green, 2 blue).
constexpr int kPhysical[4][4] = {{0, 1, 2, 3}, {1, 0, 3, 2}, {2, 3, 0, 1}, {3, 2, 1, 0}};
constexpr int kColour[4] = {0, 1, 1, 2};  // by physical index
constexpr float kTrailsDaylightK = 5500.0f;  // Rawr 17U fork: the run's white on AUTO (photographic daylight)
}  // namespace

TrailsSession& TrailsSession::instance() {
    static TrailsSession session;
    return session;
}

void TrailsSession::arm(int64_t frameExposureNs, uint32_t previewWidth) {
    std::lock_guard<std::mutex> lock(mutex_);
    armed_ = true;
    resultRequested_ = false;
    frameExposureNs_ = frameExposureNs;
    previewWidth_ = previewWidth ? previewWidth : 960;
    stack_.reset();
    template_ = {};
    width_ = height_ = 0;
    status_ = {};
    preview_ = {};
    TRAILS_LOG("TRAILS_ARM frameMs=%lld previewWidth=%u", static_cast<long long>(frameExposureNs / 1'000'000), previewWidth_);
}

void TrailsSession::disarm() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (armed_ || stack_)
        TRAILS_LOG("TRAILS_DISARM frames=%u refused=%u", status_.frames, status_.refused);
    armed_ = false;
    resultRequested_ = false;
    stack_.reset();
    template_ = {};
    preview_ = {};
}

bool TrailsSession::armed() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return armed_;
}

bool TrailsSession::offer(const SingleFrameSnapshot& snapshot) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!armed_ || resultRequested_ || !snapshot.frame) return false;
    const auto& f = *snapshot.frame;
    const auto& md = f.metadata;
    // Only the run's own long frames: a frame far off the planned exposure (the viewfinder's, after a mix-up) is
    // left out of the stack.
    const double ratio = frameExposureNs_ > 0 ? double(md.exposureTimeNs) / double(frameExposureNs_) : 1.0;
    if (ratio < 0.9 || ratio > 1.1 || f.raw16.empty() || !md.cameraContext ||
        f.packedRowStrideBytes != f.width * sizeof(uint16_t)) {
        ++status_.refused;
        TRAILS_LOG("TRAILS_REFUSED requestId=%llu exposureMs=%lld plannedMs=%lld", static_cast<unsigned long long>(f.requestId),
                   static_cast<long long>(md.exposureTimeNs / 1'000'000), static_cast<long long>(frameExposureNs_ / 1'000'000));
        return false;
    }
    const auto begin = std::chrono::steady_clock::now();
    if (!stack_ || f.width != width_ || f.height != height_) {
        const uint32_t cfa = md.cameraContext->rawPreviewCfa < 4 ? md.cameraContext->rawPreviewCfa : 0;
        rawr::astro_stack::TrailsConfig cfg;
        cfg.width = f.width & ~1u;
        cfg.height = f.height & ~1u;
        for (int j = 0; j < 4; ++j) {
            const int phys = kPhysical[cfa][j];
            cfg.black[j] = md.blackLevelPhysicalRggb[phys];
            cfg.colorAt[j] = kColour[phys];
            black_[j] = cfg.black[j];
            wb_[j] = md.colorCorrectionGainsRggb[phys] > 0 ? md.colorCorrectionGainsRggb[phys] : 1.0f;
        }
        cfg.white = md.effectiveWhiteLevel > 0 ? md.effectiveWhiteLevel : 1023.0f;
        cfg.outputScale = 1.0f;
        // Rawr 17U fork: the lens' focal length in pixels, for a phone that tilts during the run (Trails.cpp).
        if (md.focalLengthMm && *md.focalLengthMm > 0 && md.cameraContext->sensorPhysicalSizeMm[0] > 0)
            cfg.focalPx = *md.focalLengthMm / md.cameraContext->sensorPhysicalSizeMm[0] * float(cfg.width);
        // Dec 18: the trail's brightness from every site, white balanced (the run's gains).
        for (int j = 0; j < 4; ++j) cfg.wbGains[j] = wb_[j] > 0 ? wb_[j] / std::max(1e-3f, 0.5f * (wb_[1] + wb_[2])) : 1.0f;
        // adb switches (Dec 18; default on): debug.rawr.trails_align 0 = frames not moved back onto the first by the
        // ground; debug.rawr.trails_smear 0 = smeared frames kept; debug.rawr.trails_soft 0 = trails not softened;
        // debug.rawr.trails_streaks 0 = planes / satellites kept (light not checked against the neighbouring frames).
        {
            char v[PROP_VALUE_MAX] = {};
            if (__system_property_get("debug.rawr.trails_align", v) > 0 && v[0] == '0') cfg.align = false;
            v[0] = '\0';
            if (__system_property_get("debug.rawr.trails_smear", v) > 0 && v[0] == '0') {
                cfg.smearRatio = 0.0f;
                cfg.fillGaps = 0;
            }
            v[0] = '\0';
            if (__system_property_get("debug.rawr.trails_soft", v) > 0 && v[0] == '0') cfg.trailSoften = false;
            v[0] = '\0';
            if (__system_property_get("debug.rawr.trails_streaks", v) > 0 && v[0] == '0') cfg.removeStreaks = false;
            TRAILS_LOG("TRAILS_CONFIG align=%d focalPx=%.0f smear=%.2f fill=%u soften=%d streaks=%d wb=%.2f,%.2f,%.2f,%.2f",
                       cfg.align ? 1 : 0, double(cfg.focalPx), double(cfg.smearRatio), cfg.fillGaps, cfg.trailSoften ? 1 : 0,
                       cfg.removeStreaks ? 1 : 0, double(cfg.wbGains[0]),
                       double(cfg.wbGains[1]), double(cfg.wbGains[2]), double(cfg.wbGains[3]));
        }
        try {
            stack_ = std::make_unique<rawr::astro_stack::TrailsStack>(
                cfg, [](const std::string& line) { TRAILS_LOG("%s", line.c_str()); });
        } catch (const std::exception& e) {
            TRAILS_LOG("TRAILS_START_FAILED %s", e.what());
            armed_ = false;
            return false;
        }
        width_ = f.width;
        height_ = f.height;
    }
    if (f.width != (f.width & ~1u) || f.height != (f.height & ~1u)) {
        // Odd sizes: never on the X14U; the stack takes the even part.
        std::vector<uint16_t> even(std::size_t(width_ & ~1u) * (height_ & ~1u));
        const auto* src = reinterpret_cast<const uint16_t*>(f.raw16.data());
        for (uint32_t y = 0; y < (height_ & ~1u); ++y)
            std::memcpy(&even[std::size_t(y) * (width_ & ~1u)], src + std::size_t(y) * width_, (width_ & ~1u) * 2);
        stack_->add(even.data());
    } else {
        stack_->add(reinterpret_cast<const uint16_t*>(f.raw16.data()));
    }
    // The newest frame stands in for the result's metadata (camera, colour, tone, focus); its pixels aren't kept.
    template_.tonemapParams = snapshot.tonemapParams;
    template_.aePostGain = snapshot.aePostGain;
    template_.filmEnabled = snapshot.filmEnabled;
    template_.filmLook = snapshot.filmLook;
    template_.copyResult = snapshot.copyResult;
    auto meta = std::make_shared<imaging::RawSnapshot>();
    meta->requestId = f.requestId;
    meta->timestampNs = f.timestampNs;
    meta->width = f.width;
    meta->height = f.height;
    meta->packedRowStrideBytes = f.packedRowStrideBytes;
    meta->sourceRowStrideBytes = f.sourceRowStrideBytes;
    meta->sourcePixelStrideBytes = f.sourcePixelStrideBytes;
    meta->metadata = f.metadata;
    meta->colorState = f.colorState;
    // Rawr 17U fork (Paulo, Dec 28: a 24 min run came out strongly blue): on AUTO the camera's white balance took the
    // dark sky for lamp light (red 1.44, blue 2.55). The run gets one fixed daylight white, in the build-up and the
    // result; a white balance set by hand stays. The stack itself keeps the camera's gains.
    float shownWb[4] = {wb_[0], wb_[1], wb_[2], wb_[3]};
    constexpr int32_t kAwbAuto = 1;  // ACAMERA_CONTROL_AWB_MODE_AUTO
    const bool daylight = md.awbMode == kAwbAuto && color::setDaylightWhite(meta->metadata, kTrailsDaylightK);
    if (daylight) {
        meta->colorState = color::deriveFrameColorTransform(meta->metadata, color::PreviewColorMode::Auto);
        const uint32_t cfa = md.cameraContext->rawPreviewCfa < 4 ? md.cameraContext->rawPreviewCfa : 0;
        for (int j = 0; j < 4; ++j) shownWb[j] = meta->metadata.colorCorrectionGainsRggb[kPhysical[cfa][j]];
    }
    if (status_.offered == 0) {
        const auto& g = meta->metadata.colorCorrectionGainsRggb;
        TRAILS_LOG("TRAILS_WHITE daylight=%d awbMode=%d camera=%.3f,%.3f used=%.3f,%.3f color=%s", daylight ? 1 : 0,
                   int(md.awbMode), double(md.colorCorrectionGainsRggb[0]), double(md.colorCorrectionGainsRggb[3]),
                   double(g[0]), double(g[3]), meta->colorState.source.c_str());
        firstNs_ = f.timestampNs;
    }
    lastNs_ = f.timestampNs + uint64_t(std::max<int64_t>(0, int64_t(md.exposureTimeNs)));
    template_.frame = std::move(meta);

    const auto pv = stack_->preview(previewWidth_, shownWb);
    preview_.width = pv.width;
    preview_.height = pv.height;
    preview_.rgba = pv.rgba;
    preview_.frames = stack_->frames();
    ++preview_.version;
    status_.frames = stack_->frames();
    ++status_.offered;
    status_.lastAddMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    const auto& lf = stack_->lastFrame();
    TRAILS_LOG("TRAILS_ADD n=%u requestId=%llu exposureMs=%lld ms=%.0f preview=%ux%u gain=%.1f noise=%.2f used=%d "
               "shift=%.2f,%.2f zoom=%.4f%% groundFound=%d sharp=%.3f filled=%u dropped=%u", status_.frames,
               static_cast<unsigned long long>(f.requestId), static_cast<long long>(md.exposureTimeNs / 1'000'000),
               status_.lastAddMs, pv.width, pv.height, double(pv.gain), double(stack_->noise()), lf.used ? 1 : 0,
               double(lf.dx), double(lf.dy), double(lf.zoom) * 100.0, lf.shiftFound ? 1 : 0, double(lf.sharpness),
               lf.filled, stack_->dropped());
    return true;
}

bool TrailsSession::preview(uint32_t sinceVersion, Preview& out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (preview_.rgba.empty() || preview_.version == sinceVersion) return false;
    out = preview_;
    return true;
}

TrailsSession::Status TrailsSession::status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    Status s = status_;
    if (stack_) s.hotPixels = stack_->hotPixels();
    s.resultPending = resultRequested_;
    return s;
}

bool TrailsSession::requestResult() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!stack_ || stack_->frames() == 0 || !template_.frame) return false;
    resultRequested_ = true;
    return true;
}

std::optional<SingleFrameSnapshot> TrailsSession::takeResult() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!resultRequested_ || !stack_ || !template_.frame) return std::nullopt;
    resultRequested_ = false;
    try {
        const auto r = stack_->render();
        SingleFrameSnapshot out = template_;
        auto frame = std::make_shared<imaging::RawSnapshot>(*template_.frame);
        frame->raw16.resize(std::size_t(frame->width) * frame->height * sizeof(uint16_t));
        auto* dst = reinterpret_cast<uint16_t*>(frame->raw16.data());
        const uint32_t w = width_ & ~1u;
        for (uint32_t y = 0; y < frame->height; ++y)
            for (uint32_t x = 0; x < frame->width; ++x) {
                const uint32_t sy = std::min(y, (height_ & ~1u) - 1), sx = std::min(x, w - 1);
                dst[std::size_t(y) * frame->width + x] = r.cfa[std::size_t(sy) * w + sx];
            }
        frame->metadata.sourceFrames = {r.frames + r.dropped, r.frames, frameExposureNs_,
                                        lastNs_ > firstNs_ ? int64_t(lastNs_ - firstNs_) : 0};
        out.frame = std::move(frame);
        out.modeNote = trailsNote(r.frames, r.dropped, double(frameExposureNs_) / 1e9,
                                  lastNs_ > firstNs_ ? double(lastNs_ - firstNs_) / 1e9 : 0.0);
        TRAILS_LOG("TRAILS_RESULT frames=%u dropped=%u filled=%u moved=%u maxShift=%.2f ground=%d hot=%u trailGroups=%u "
                   "clippedOut=%u renderMs=%.0f", r.frames, r.dropped, r.filled, r.moved, double(r.maxShift), r.ground ? 1 : 0,
                   r.hotPixels, r.trailGroups, r.clippedOut, r.ms);
        // The run is over: the stack goes with it.
        armed_ = false;
        stack_.reset();
        template_ = {};
        preview_ = {};
        return out;
    } catch (const std::exception& e) {
        TRAILS_LOG("TRAILS_RESULT_FAILED %s", e.what());
        return std::nullopt;
    }
}

}  // namespace rawrcam::capture
