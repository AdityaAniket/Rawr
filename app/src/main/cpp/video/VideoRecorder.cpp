#include "video/VideoRecorder.h"
#include "video/VideoPathState.h"

#include <android/log.h>
#include <android/native_window_jni.h>
#include <vulkan/vulkan_android.h>

#include <algorithm>
#include <vector>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <sys/system_properties.h>
#include <optional>
#include <stdexcept>
#include <string>

#include "develop/render/RenderedStillTypes.h"
#include "raw_highlight/Coloropp.hpp"
#include "tonemap_video_linear.h"
#include "tonemap_video_rgb10a2.h"
#include "tonemap_video_rgba8.h"
#include "geometry/Stabilizer.h"
#include "camera/DigitalZoom.h"
#include "video/VideoOutput.h"
#include "vulkan/VulkanContext.h"
#include "color/FilmExposure.h"
namespace rawrcam::video {
namespace {
// Rawr 17U fork, rolling shutter correction: off by default - debug.rawr.stab.rs 1 on, -1 the opposite sign (to test
// which way the sensor reads); debug.rawr.stab.readout_ms the readout when the camera reports none (default 10).
// Measured on the 17U (vrs2, Dec 14): the camera reports a 7.6 ms readout, so natural pans (up to 20 deg/s) slant a
// frame by at most ~7 px; frame-to-frame wobble was 1.2-2.1 px with or without it. Kept for slower sensors.
int rollingShutterMode() {
    static int64_t checkedNs = -1;
    static int mode = 0;
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    const int64_t ns = int64_t(now.tv_sec) * 1'000'000'000 + now.tv_nsec;
    if (checkedNs < 0 || ns - checkedNs > 1'000'000'000) {
        char value[PROP_VALUE_MAX] = {};
        __system_property_get("debug.rawr.stab.rs", value);
        mode = value[0] == '1' ? 1 : (value[0] == '-' ? -1 : 0);
        checkedNs = ns;
    }
    return mode;
}
int64_t rollingShutterFallbackNs() {
    static int64_t checkedNs = -1;
    static int64_t readout = 10'000'000;
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    const int64_t ns = int64_t(now.tv_sec) * 1'000'000'000 + now.tv_nsec;
    if (checkedNs < 0 || ns - checkedNs > 1'000'000'000) {
        char value[PROP_VALUE_MAX] = {};
        if (__system_property_get("debug.rawr.stab.readout_ms", value) > 0) {
            const int ms = std::atoi(value);
            readout = ms >= 0 && ms <= 60 ? int64_t(ms) * 1'000'000 : readout;
        }
        checkedNs = ns;
    }
    return readout;
}

// Gyro stabilisation (geometry/Stabilizer.h): the warp that takes this frame's shake (and, with horizon levelling,
// its tilt) out: a shift in RAW pixels and a rotation about the record crop's centre, kept inside the margin the crop
// leaves in the image area minus an 8-pixel apron for the demosaic. Publishes that margin as angles so the gyro
// integrator keeps its shake within it. nullopt when off.
std::optional<VideoFastPath::Warp> stabilizerWarp(const VideoDemosaic& demosaic, const VideoKeptArea& keptArea,
                                                  bool turnAvailable, bool half = false) {
    using namespace rawrcam::geometry;
    const float focal = stabilizerFocalPx().load(std::memory_order_relaxed);
    // The fractional reduction records the whole area: no margin to move the frame in. A recording that follows the
    // zoom (Rawr 17U fork) is built resampled but at 1x records its base area 1:1, so it is stabilised there; zoomed
    // in it is not, and the OIS takes over again (StabilizerState.applied).
    if (!stabilizerEnabled().load(std::memory_order_relaxed) || !(focal > 0.0f) || demosaic.sensorScale() != 1u ||
        (demosaic.resampled() && !demosaic.liveAtBase())) {
        stabilizerRoomX().store(0.0f, std::memory_order_relaxed);
        stabilizerRoomY().store(0.0f, std::memory_order_relaxed);
        stabilizerRoomRoll().store(0.0f, std::memory_order_relaxed);
        return std::nullopt;
    }
    const VideoKeptArea kept = keptArea.valid() ? keptArea
                                                : VideoKeptArea{0, 0, demosaic.rawWidth(), demosaic.rawHeight()};
    constexpr int32_t kApron = 8;
    const int32_t cx = int32_t(demosaic.cropX()), cy = int32_t(demosaic.cropY());
    // The 2x pass (1080p from the 4K crop) works on a source twice the output a side: the window is that source.
    const int32_t w = int32_t(demosaic.outputWidth()) * (half ? 2 : 1);
    const int32_t h = int32_t(demosaic.outputHeight()) * (half ? 2 : 1);
    const int32_t left = cx - int32_t(kept.x) - kApron, right = int32_t(kept.x + kept.width) - (cx + w) - kApron;
    const int32_t top = cy - int32_t(kept.y) - kApron, bottom = int32_t(kept.y + kept.height) - (cy + h) - kApron;
    const float marginX = float(std::max(0, std::min(left, right))), marginY = float(std::max(0, std::min(top, bottom)));
    const float halfW = 0.5f * float(w), halfH = 0.5f * float(h);
    // Horizon levelling zooms in (scale < 1 samples a smaller window) so the frame can turn kLevelTurn. The zoom it
    // needs depends on the sensor mode's rows: 4K from 2560 rows turns ~10 degrees at 1.1x, but from 2304 rows
    // 1.1x only allowed ~5.5 (measured on the 17U: a 21 degree tilt was levelled by ~5.5). So the zoom is the
    // smallest of 1.1x and what kLevelTurn needs with this recording's margins, up to kMaxLevelZoom.
    constexpr float kMinLevelZoom = kStabMinLevelZoom;
    // Turning needs the turned shader variant (sub-pixel resampling, about twice the GPU work of the regular pass on
    // the 17U), so only horizon levelling turns; plain stabilisation moves the crop in even steps for free.
    // Rawr 17U fork: the frame also turns against the hand's roll whenever the turned variant can run - with
    // Level horizon, and at 30 fps and below without it (Paulo, Dec 13, vfilm48: plain stabilisation only shifted
    // the crop, so the roll shake went through untouched). At 60 fps without Level horizon the plain pass stays.
    static int64_t intervalPrevNs = 0;
    static float intervalNs = 33.3e6f;
    {
        const int64_t now = stabilizerFrameTimeNs().load(std::memory_order_relaxed);
        if (intervalPrevNs != 0 && now > intervalPrevNs && now - intervalPrevNs < 200'000'000)
            intervalNs += 0.2f * (float(now - intervalPrevNs) - intervalNs);
        intervalPrevNs = now;
    }
    const bool levelling = stabilizerLevelHorizon().load(std::memory_order_relaxed) && turnAvailable;
    const bool turning = turnAvailable && (levelling || intervalNs > 25e6f);
    // Chosen on a take's first frame and kept for the take, so a sensor mode change mid-take can't jump the zoom
    // (maxTurn below still follows the current margins, so the corners stay covered).
    static float levelScale = 1.0f / kMinLevelZoom;
    static int64_t levelScaleNs = 0;
    float scale = 1.0f;
    // Rawr 17U fork: Strong zooms 1.1x whenever the frame turns, so the shift has ~290 px a side in 4K instead of
    // ~120 (Paulo, Dec 13, vfilm51b: Strong without Level horizon left 97% of the sideways shake).
    const bool strongZoom = turning && !levelling && stabilizerStrongZoom().load(std::memory_order_relaxed);
    if (strongZoom) scale = 1.0f / kMinLevelZoom;
    if (levelling) {
        const int64_t nowNs = stabilizerFrameTimeNs().load(std::memory_order_relaxed);
        // Same rule as the idle viewfinder's (geometry/Stabilizer.h stabilizerPreviewZoom).
        if (nowNs - levelScaleNs > 500'000'000 || nowNs < levelScaleNs)
            levelScale = stabilizerLevelScale(halfW, halfH, marginX, marginY);
        levelScaleNs = nowNs;
        scale = levelScale;
    }
    // Room for the window's corners: half the frame plus the margin, against the scaled, turned half frame.
    const auto fits = [&](float angle, float sx, float sy) {
        const float c = std::cos(angle), sn = std::fabs(std::sin(angle));
        return scale * (halfW * c + halfH * sn) + std::fabs(sx) <= halfW + marginX &&
               scale * (halfW * sn + halfH * c) + std::fabs(sy) <= halfH + marginY;
    };
    const auto maxTurn = [&](float sx, float sy) {
        if (!fits(0.0f, sx, sy)) return 0.0f;
        float lo = 0.0f, hi = 0.17f;  // the fast pass's RGB tile ring is sized for ~10 degrees with the levelling zoom
        for (int i = 0; i < 16; ++i) {
            const float mid = 0.5f * (lo + hi);
            (fits(mid, sx, sy) ? lo : hi) = mid;
        }
        return lo;
    };
    const float roomX = halfW + marginX - scale * halfW, roomY = halfH + marginY - scale * halfH;
    stabilizerRoomX().store(roomX / focal, std::memory_order_relaxed);
    stabilizerRoomY().store(roomY / focal, std::memory_order_relaxed);
    // Without Level horizon (no zoom) the turn against the hand's roll gets at most what leaves 70% of the margin to
    // the shift: in 4K the side margin is ~120 px, and a full turn left none (vfilm49b: the sideways shake was
    // clipped on 67% of the frames).
    const auto rollRoom = [&]() {
        if (levelling) return maxTurn(0.0f, 0.0f);
        // 70% of the room the zoom leaves (the margin itself without the zoom).
        const float keepX = 0.7f * (halfW + marginX - scale * halfW), keepY = 0.7f * (halfH + marginY - scale * halfH);
        return maxTurn(keepX, keepY);
    };
    const float turnRoom = turning ? rollRoom() : 0.0f;
    stabilizerRoomRoll().store(turnRoom, std::memory_order_relaxed);
    const int64_t frameNs = stabilizerFrameTimeNs().load(std::memory_order_relaxed);
    StabilizerSample shake;
    VideoFastPath::Warp warp{};
    bool rsReported = false;
    int64_t rsReadoutNs = 0;
    warp.cosAngle = scale;
    warp.turn = turning;
    // The gyro sample for this frame is taken 8 ms before its timestamp: on the 17U (vfilm48, 4K 30 fps walking)
    // the image moved about a quarter of a frame before the gyro said, and the correction landed that late.
    constexpr int64_t kGyroLeadNs = 8'000'000;
    if (!stabilizerTrack().at(frameNs - kGyroLeadNs, shake)) return warp;
    // A camera turn about y moves the scene sideways in the image, about x up and down: the window follows the
    // scene. A turn about the lens axis turns the scene the other way, so the window turns back by the same angle
    // (checked on the 17U: the applied turn cancels the camera's roll in the recorded video).
    const float want[2] = {-shake.yaw * focal, shake.pitch * focal};
    float angle = -shake.roll;
    if (turning) {
        // Turn first (level, or the hand's roll), then shift with what is left.
        const float turn = turnRoom;
        angle = std::clamp(angle, -turn, turn);
        const float c = std::cos(angle), sn = std::fabs(std::sin(angle));
        float leftX = std::max(0.0f, halfW + marginX - scale * (halfW * c + halfH * sn));
        float leftY = std::max(0.0f, halfH + marginY - scale * (halfW * sn + halfH * c));
        // Rawr 17U fork, rolling shutter: the sensor reads its rows one after another over [readout]; a row read later
        // saw the camera turned further. Each row gets the extra shift of the camera's turn between the frame's
        // stabilisation time (the centre row) and its own, from the gyro's integrated turn, linear over the frame.
        // Its largest extra at the window's top and bottom rows comes out of the room the shift has.
        const int rsMode = rollingShutterMode();
        int64_t readoutNs = stabilizerReadoutNs().load(std::memory_order_relaxed);
        rsReported = readoutNs > 0;
        if (!rsReported) readoutNs = rollingShutterFallbackNs();
        StabilizerSample early, late;
        if (rsMode != 0 && readoutNs > 0 &&
            stabilizerTrack().at(frameNs - kGyroLeadNs - readoutNs / 2, early) &&
            stabilizerTrack().at(frameNs - kGyroLeadNs + readoutNs / 2, late)) {
            const float rows = float(demosaic.rawHeight());
            // The sign as measured on the 17U (vrs1, Dec 14: the first guess left the verticals of a pan slanted more
            // than its opposite, by about twice the 7.6 ms readout's effect): the RAW's rows come the other way.
            const float sign = rsMode < 0 ? -1.0f : 1.0f;
            warp.rsPerRowX = sign * (late.rawYaw - early.rawYaw) * focal / rows;
            warp.rsPerRowY = sign * -(late.rawPitch - early.rawPitch) * focal / rows;
            warp.rsCentreRow = 0.5f * rows;
            const float edgeRows = halfH + marginY;
            leftX = std::max(0.0f, leftX - std::fabs(warp.rsPerRowX) * edgeRows);
            leftY = std::max(0.0f, leftY - std::fabs(warp.rsPerRowY) * edgeRows);
            rsReadoutNs = readoutNs;
        }
        warp.shiftX = std::clamp(want[0], -leftX, leftX);
        warp.shiftY = std::clamp(want[1], -leftY, leftY);
    } else {
        // Even crop steps (the CFA phase) in the regular pass. Hysteresis: the crop only moves when the wanted shift
        // is more than 1.5 px from where it is, so a shift hovering at a step boundary doesn't toggle 0/2 px.
        static float applied[2] = {0.0f, 0.0f};
        static int64_t lastFrameNs = 0;
        if (frameNs - lastFrameNs > 500'000'000 || frameNs < lastFrameNs) applied[0] = applied[1] = 0.0f;
        lastFrameNs = frameNs;
        const float room[2] = {float(int32_t(roomX) & ~1), float(int32_t(roomY) & ~1)};
        for (int i = 0; i < 2; ++i) {
            const float target = std::clamp(want[i], -room[i], room[i]);
            if (std::fabs(target - applied[i]) > 1.5f)
                applied[i] = std::clamp(float(std::lround(target * 0.5f) * 2), -room[i], room[i]);
        }
        warp.shiftX = applied[0];
        warp.shiftY = applied[1];
        angle = 0.0f;
    }
    warp.cosAngle = scale * std::cos(angle);
    warp.sinAngle = scale * std::sin(angle);
    // Per-frame trace for checking the gyro/frame timing offline (`adb logcat -s RawrStab`).
    // raw = the camera's integrated turn as pixels (x, y) and roll in degrees, before smoothing.
    __android_log_print(ANDROID_LOG_INFO, "RawrStab",
                        "STAB t=%lld want=%.2f,%.2f applied=%.2f,%.2f room=%.0f,%.0f raw=%.2f,%.2f,%.3f focal=%.1f "
                        "roll=%.3f,%.3f zoom=%.3f maxRoll=%.2f rs=%.2f,%.2f readout=%.1f%s",
                        static_cast<long long>(frameNs), want[0], want[1], warp.shiftX, warp.shiftY, marginX, marginY,
                        -shake.rawYaw * focal, shake.rawPitch * focal, shake.rawRoll * 57.29578f, focal,
                        -shake.roll * 57.29578f, angle * 57.29578f, 1.0f / scale,
                        turnRoom * 57.29578f, warp.rsPerRowX * float(demosaic.rawHeight()),
                        warp.rsPerRowY * float(demosaic.rawHeight()), double(rsReadoutNs) / 1e6,
                        rsReported ? "" : "(est)");
    return warp;
}
}  // namespace
rawr::post::StillDistortionCorrection VideoRecorder::distortionFor(const rawrcam::geometry::LensDistortionModel& lens,
                                                                  uint32_t rawWidth, uint32_t rawHeight) {
    const auto& demosaic = *resources_.demosaic_;
    // RAW pixels per output pixel: 1, 2 or the fractional reduction's scale.
    const float scale = demosaic.sourceScale();
    const uint32_t cropX = demosaic.cropX(), cropY = demosaic.cropY();
    const uint32_t cropW = demosaic.sourceWidth(), cropH = demosaic.sourceHeight();
    auto& c = distortionCache_;
    const bool same = c.valid && c.rawWidth == rawWidth && c.rawHeight == rawHeight && c.cropX == cropX &&
                      c.cropY == cropY && c.cropW == cropW && c.cropH == cropH && c.lens.k == lens.k &&
                      c.lens.fx == lens.fx && c.lens.cx == lens.cx && c.lens.outputScale == lens.outputScale &&
                      c.lens.width == lens.width && c.lens.height == lens.height;
    if (same) return c.correction;
    c = {lens, rawWidth, rawHeight, cropX, cropY, cropW, cropH, {}, true};
    const auto model = rawrcam::geometry::scaledTo(lens, rawWidth, rawHeight);
    if (!model) {  // another aspect: record as is
        __android_log_print(ANDROID_LOG_INFO, "RawrNativeVideo", "VIDEO_DISTORTION_SKIPPED lens=%ux%u raw=%ux%u",
                            lens.width, lens.height, rawWidth, rawHeight);
        return c.correction;
    }
    // Only the record crop is demosaiced: zoom just enough that every output
    // pixel samples inside it. The idle video viewfinder uses the same scale.
    const double outputScale = rawrcam::geometry::containedOutputScale(*model, cropX, cropY, cropW, cropH);
    auto& d = c.correction;
    d.enabled = true;
    d.model = rawr::post::StillDistortionCorrection::Model::Rational;
    d.intrinsic = {float(model->fx), float(model->fy), float(model->cx), float(model->cy), 0.0f};
    d.distortion = {float(model->k[0]), float(model->k[1]), float(model->k[2]), float(model->k[3]),
                    float(model->k[4])};
    d.rationalDenominator = {float(model->k[5]), float(model->k[6]), float(model->k[7])};
    d.outputFocal = {float(model->fx * outputScale), float(model->fy * outputScale)};
    d.frameOrigin = {float(cropX), float(cropY)};
    d.frameScale = scale;
    __android_log_print(ANDROID_LOG_INFO, "RawrNativeVideo",
                        "VIDEO_DISTORTION_CORRECTION raw=%ux%u crop=%u,%u %ux%u scale=%.4f outputScale=%.5f", rawWidth,
                        rawHeight, cropX, cropY, cropW, cropH, scale, outputScale);
    return c.correction;
}
namespace {
// Rawr 17U fork: the encoding the frame is written in (tonemap::color gamut/transfer ids), for the front camera box.
std::array<uint32_t, 2> pipEncoding(const tonemap::TonemapParams& p) {
    using tonemap::RenderTransform;
    if (p.renderTransform == RenderTransform::Log)
        return {uint32_t(p.outputSpace.gamut), uint32_t(p.outputSpace.transfer)};
    if (p.renderTransform == RenderTransform::Rec709 ||
        (p.renderTransform == RenderTransform::AgX && p.outputSpace.transfer == tonemap::color::TransferFunction::Rec709))
        return {uint32_t(tonemap::color::Gamut::SRgbRec709), uint32_t(tonemap::color::TransferFunction::Rec709)};
    return {uint32_t(tonemap::color::Gamut::SRgbRec709), uint32_t(tonemap::color::TransferFunction::SRgb)};
}
}  // namespace

void VideoRecorder::record(VkCommandBuffer command, uint32_t frameSlot, uint32_t imageIndex, uint32_t rawWidth,
                           uint32_t rawHeight, const VideoDemosaic::Frame& rawFrame,
                           const std::array<float, 9>& cameraToAp1, const tonemap::TonemapParams& params,
                           rawrcam::diagnostics::GpuTimingTracker& timing, const VideoProcessingConfig& activeConfig,
                           bool monitorEnabled, const std::function<VkCommandBuffer(VkCommandBuffer)>& splitSubmit,
                           const std::function<void(VkCommandBuffer, VkImageView, uint32_t, uint32_t)>& sceneMeter,
                           const rawrcam::geometry::LensDistortionModel* lensDistortion,
                           const color::DcpProfilePtr& dcp, float dcpWeight1, uint32_t lensMirror) {
    if (!resources_.tonemap_ || imageIndex >= output_.images_.size() || frameSlot >= resources_.monitor_.size() ||
        ((rawWidth < output_.extent_.width || rawHeight < output_.extent_.height) &&
         !videoRawUnderfits(rawWidth, rawHeight, output_.extent_.width, output_.extent_.height)))
        throw std::runtime_error("video output unavailable or RAW geometry invalid");
    // Rawr 17U fork: a recording built to follow the zoom takes this frame's (before anything reads its geometry).
    resources_.demosaic_->setLiveZoom(rawrcam::camera::currentDigitalZoom());
    std::array<VkImageMemoryBarrier, 4> begins{};
    uint32_t beginCount = 0;
    auto addBegin = [&](VkImage image, VkImageLayout oldLayout, VkAccessFlags access) {
        auto& b = begins[beginCount++];
        b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.oldLayout = oldLayout;
        b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.srcAccessMask = access;
        b.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    };
    addBegin(output_.images_[imageIndex],
             output_.initialized_[imageIndex] ? output_.restingLayout() : VK_IMAGE_LAYOUT_UNDEFINED, 0);
    if (monitorEnabled)
        addBegin(resources_.monitor_[frameSlot].image,
                 resources_.monitorInitialized_[frameSlot] ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                                           : VK_IMAGE_LAYOUT_UNDEFINED,
                 resources_.monitorInitialized_[frameSlot] ? VK_ACCESS_SHADER_READ_BIT : 0);
    else if (!resources_.dummyMonitorInitialized_)
        addBegin(resources_.dummyMonitor_.image, VK_IMAGE_LAYOUT_UNDEFINED, 0);
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0,
                         nullptr, 0, nullptr, beginCount, begins.data());
    if (!monitorEnabled) resources_.dummyMonitorInitialized_ = true;
    // The slot's previous submission has retired before the slot is reused.
    resources_.collectStageTiming(frameSlot);
    // Film in video: the frame this slot held before ran the film; count its time (VIDEO_FILM_TIMING).
    if (resources_.lastFresh_[frameSlot]) {
        resources_.lastFresh_[frameSlot] = false;
        const int v = filmVariantOfSlot_[frameSlot];
        if (v >= 0 && v < int(variantFrames_.size())) {
            variantFilmMs_[v] += resources_.lastToneMs_[frameSlot];
            variantTotalMs_[v] += resources_.lastTotalMs_[frameSlot];
            ++variantFrames_[v];
            // Film governor (VideoRecorder.h): over 93% of the frame's time for a window (15 frames), one step
            // smaller; under 66% for 20 s in a row, one step larger. A step larger that had to be undone within
            // 20 s doubles that wait (up to 4 minutes): on the 17U the first version went up and down every 10-20 s
            // once the phone was hot (vfilm-long, Dec 12). The first 3 s of a recording don't count.
            if (filmGovSkip_ > 0) {
                --filmGovSkip_;
            } else {
                filmGovSumMs_ += resources_.lastTotalMs_[frameSlot];
                if (++filmGovFrames_ >= 15u) {
                    const double avg = filmGovSumMs_ / double(filmGovFrames_);
                    filmGovSumMs_ = 0.0;
                    filmGovFrames_ = 0;
                    const int before = filmLevel_;
                    if (filmGovSinceUp_ < (1 << 20)) ++filmGovSinceUp_;
                    if (avg > 0.93 * filmBudgetMs_ && filmLevel_ < 3) {
                        ++filmLevel_;
                        filmGovCalm_ = 0;
                        if (filmGovSinceUp_ <= 40) filmGovCalmNeeded_ = std::min(filmGovCalmNeeded_ * 2, 480);
                    } else if (avg < 0.66 * filmBudgetMs_ && filmLevel_ > 0) {
                        if (++filmGovCalm_ >= filmGovCalmNeeded_) {
                            --filmLevel_;
                            filmGovCalm_ = 0;
                            filmGovSinceUp_ = 0;
                        }
                    } else {
                        filmGovCalm_ = 0;
                    }
                    if (filmLevel_ != before) {
                        filmGovSkip_ = 6;  // frames in flight still ran the previous size
                        __android_log_print(ANDROID_LOG_INFO, "RawrNativeVideo",
                                            "VIDEO_FILM_GOVERNOR level=%d was=%d avgMs=%.2f budgetMs=%.2f wait=%d",
                                            filmLevel_, before, avg, double(filmBudgetMs_), filmGovCalmNeeded_);
                    }
                }
            }
        }
    }
    filmVariantOfSlot_[frameSlot] = -1;
    const VkQueryPool stagePool = resources_.stagePools_[frameSlot];
    vkCmdResetQueryPool(command, stagePool, 0, resources_.kStageQueries);
    vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, stagePool, 12);
    if (rawFrame.rawBuffer && rawFrame.rawStridePixels < rawWidth)
        throw std::runtime_error("video RAW buffer stride is invalid");
    if (rawFrame.rawBuffer) {
        VkBufferMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        barrier.buffer = rawFrame.rawBuffer;
        barrier.size = VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0,
                             nullptr, 1, &barrier, 0, nullptr);
    }
    auto developedFrame = rawFrame;
    if (!activeConfig.lensShadingEnabled) {
        developedFrame.lensShading = nullptr;
        developedFrame.lensShadingCount = 0;
    }
    const auto finishFrame = [&] {
        if (monitorEnabled) {
            VkImageMemoryBarrier monitorReady{};
            monitorReady.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            monitorReady.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
            monitorReady.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            monitorReady.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            monitorReady.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            monitorReady.image = resources_.monitor_[frameSlot].image;
            monitorReady.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                 0, 0, nullptr, 0, nullptr, 1, &monitorReady);
            resources_.monitorInitialized_[frameSlot] = true;
        }
        output_.initialized_[imageIndex] = true;
    };
    // 17U fast path: RAW -> P010 in one pass when no stage needs neighbouring
    // pixels after the demosaic (and no DCP/geometry). Otherwise the full path below.
    const char* fastReason = nullptr;
    // Rawr 17U fork: film in video - SDR only (a film print is a display look: LOG and HLG / PQ keep the tonemap),
    // and not with a DCP (its stage rewrites the linear image the film reads).
    using TF = tonemap::color::TransferFunction;
    const TF transfer = params.outputSpace.transfer;
    const bool filmWanted = film_ && params.renderTransform != tonemap::RenderTransform::Log && transfer != TF::Hlg &&
                            transfer != TF::Pq && transfer != TF::HlgOpenDrt && transfer != TF::PqOpenDrt && !dcp;
    if (film_ && !filmLogged_) {
        filmLogged_ = true;
        __android_log_print(ANDROID_LOG_INFO, "RawrNativeVideo",
                            "VIDEO_FILM state=%s film=%d paper=%d out=%ux%u renderTransform=%u transfer=%u dcp=%d",
                            filmWanted ? "on" : "off_for_this_recording", filmLook_.film, filmLook_.paper,
                            output_.extent_.width, output_.extent_.height, uint32_t(params.renderTransform),
                            uint32_t(transfer), dcp ? 1 : 0);
    }
    if (!resources_.fast_ || !resources_.fastBake_)
        fastReason = "unavailable";
    else if (!(resources_.fast_->half() ? resources_.demosaic_->fastHalfGeometry()
                                        : resources_.demosaic_->fastGeometry()))
        fastReason = "raw_geometry";  // Rawr 17U fork: a lens switched while recording to a RAW without the 1:1 crop
    else if (!output_.yuv() || imageIndex >= VideoOutput::kYuvImages || !output_.yuvFrames_[imageIndex].buffer)
        fastReason = "no_yuv";
    else if (activeConfig.highlightEnabled)
        fastReason = "highlight";
    else if (rawFrame.noiseProfileValid && activeConfig.waveletDenoiseStrength > 0.0f)
        fastReason = "denoise";
    else if (resources_.processingKey_.fccSteps != 0u || resources_.processingKey_.defringeStrength > 0.0f)
        fastReason = "fcc_defringe";
    else if (dcp)
        fastReason = "dcp";
    else if (lensDistortion || lensMirror != 0u)
        fastReason = "geometry";
    else if (resources_.demosaic_->liveZoom() && !resources_.demosaic_->liveAtBase())
        fastReason = "zoom";  // Rawr 17U fork: zoomed in a recording that follows the zoom; back at 1x it returns.
    // The film runs inside the fast pass (VideoFastPath's film mode); without it, in the full path below.
    const bool filmFused = filmWanted && !fastReason && resources_.fast_->filmAvailable();
    if (filmWanted && !fastReason && !filmFused) fastReason = "film";
    videoPathState().store(fastReason ? fastReason : "fast", std::memory_order_relaxed);
    // Rawr 17U fork: the full path never gets the stabilisation (the fast path marks its frames below).
    if (fastReason) rawrcam::geometry::stabilizerLastFrameApplied().store(0, std::memory_order_relaxed);
    if (!resources_.fastLogged_) {
        resources_.fastLogged_ = true;
        __android_log_print(ANDROID_LOG_INFO, "RawrNativeVideo", "VIDEO_FAST_PATH active=%d reason=%s live=%d",
                            fastReason ? 0 : 1, fastReason ? fastReason : "none",
                            resources_.demosaic_->liveZoom() ? 1 : 0);
        resources_.fastZoomed_ = fastReason && std::strcmp(fastReason, "zoom") == 0;
    } else if (resources_.fast_ && resources_.demosaic_->liveZoom()) {
        const bool zoomed = fastReason && std::strcmp(fastReason, "zoom") == 0;
        if (zoomed != resources_.fastZoomed_) {
            resources_.fastZoomed_ = zoomed;
            __android_log_print(ANDROID_LOG_INFO, "RawrNativeVideo", "VIDEO_FAST_PATH switch active=%d reason=%s",
                                fastReason ? 0 : 1, fastReason ? fastReason : "none");
        }
    }
    if (!fastReason) {
        tonemap::TonemapRecordInfo bakeTone{};
        bakeTone.cameraToWorkingColumnMajor3x3 = cameraToAp1.data();
        bakeTone.params = params;
        const auto& buffer = *output_.yuvFrames_[imageIndex].buffer;
        // With the film, horizon levelling runs the turned film variant (Paulo, Dec 13: the release had film
        // recordings without it).
        const auto warp = stabilizerWarp(*resources_.demosaic_, resources_.processingKey_.kept,
                                         filmFused ? resources_.fast_->filmTurnAvailable()
                                                   : resources_.fast_->turnAvailable(),
                                         resources_.fast_->half());
        VideoFastPath::FilmPass filmPass{};
        if (filmFused) {
            const VkExtent2D filmSize = videoFilmExtent(output_.extent_.width, output_.extent_.height, filmLook_);
            filmPass.width = filmSize.width;
            filmPass.height = filmSize.height;
            filmPass.run = [&, filmSize](VkCommandBuffer cmd, uint32_t slot, VkImageView in, VkImageView out) {
                const bool ok = runFilmEngine(cmd, slot, in, out, VK_FORMAT_R16G16B16A16_SFLOAT, filmSize,
                                              rawFrame.cameraToLinearSrgb, params);
                if (ok) ++filmFrames_;
                return ok;
            };
        }
        rawrcam::geometry::stabilizerLastFrameApplied().store(warp ? 1 : 0, std::memory_order_relaxed);
        const VideoFastPath::EncoderTarget target{buffer.buffer,       buffer.yOffsetWords, buffer.yStrideWords,
                                                  buffer.cOffsetWords, buffer.cStrideWords, buffer.swapUV};
        resources_.fast_->record(command, frameSlot, developedFrame, *resources_.demosaic_, *resources_.fastBake_,
                                 bakeTone, target, output_.context_.queueFamily(),
                                 monitorEnabled ? resources_.monitor_[frameSlot].view : resources_.dummyMonitor_.view,
                                 monitorEnabled, stagePool, warp ? &*warp : nullptr, [&] {
                                     const auto pipSpace = pipEncoding(params);
                                     output_.recordPip(command, imageIndex, pipSpace[0], pipSpace[1]);
                                 },
                                 filmFused ? &filmPass : nullptr, bool(sceneMeter));
        // Rawr 17U fork: the scene meter (auto exposure while recording) on the pass's small camera-colour image -
        // the fast pass has no demosaiced frame for it, and without it the exposure froze when the recording began.
        if (sceneMeter) {
            const auto meterImage = resources_.fast_->meterImage(frameSlot);
            if (meterImage.view != VK_NULL_HANDLE)
                sceneMeter(command, meterImage.view, meterImage.width, meterImage.height);
        }
        timing.markVideoDemosaicDone(command, frameSlot);
        timing.markVideoPostDone(command, frameSlot);
        resources_.stagePending_[frameSlot] = true;
        finishFrame();
        return;
    }
    resources_.demosaic_->record(command, frameSlot, developedFrame);
    if (sceneMeter)
        sceneMeter(command, resources_.demosaic_->outputView(frameSlot), output_.extent_.width, output_.extent_.height);
    timing.markVideoDemosaicDone(command, frameSlot);
    vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, stagePool, 13);
    // Submitting the frame in parts lets the GPU run the encoder's own
    // input conversion between them instead of queueing it behind one long
    // command buffer.
    if (splitSubmit) command = splitSubmit(command);
    const std::array<float, 3> gains{rawFrame.wb[0], 0.5f * (rawFrame.wb[1] + rawFrame.wb[2]), rawFrame.wb[3]};
    auto& stage = *resources_.post_[frameSlot];
    rawr::post::DenoiseRequest denoise{};
    if (activeConfig.waveletDenoiseStrength > 0.0f && !develop::rendered::legacyDenoiseRequested()) {
        // Chroma denoise: the level is measured from the frames themselves and smoothed over time. The device noise profile is
        // not used (it is far off), so the first frame of a slot passes through nearly untouched.
        denoise.chroma = true;
        denoise.chromaTemporal = true;
    } else if (rawFrame.noiseProfileValid) {
        denoise.strength = activeConfig.waveletDenoiseStrength;
        denoise.detail = activeConfig.waveletDenoiseDetail;
        denoise.forceY = activeConfig.waveletDenoiseForceY;
        denoise.maxScale = activeConfig.waveletDenoiseScales;
        denoise.noiseA = rawFrame.noiseA;
        denoise.noiseB = rawFrame.noiseB;
    }
    rawr::shading::LensShadingMapView shading{};
    if (developedFrame.lensShading) {
        shading = {developedFrame.lensShadingWidth, developedFrame.lensShadingHeight, developedFrame.lensShading,
                   developedFrame.lensShadingCount};
    }
    // A fractional scale goes as 8.8 fixed point (ColoroppSensorGeometry::scale).
    const auto& demosaicGeometry = *resources_.demosaic_;
    const uint32_t coloroppScale = demosaicGeometry.resampled()
                                       ? uint32_t(std::lround(demosaicGeometry.sourceScale() * 256.0f))
                                       : demosaicGeometry.sensorScale();
    const rawr::highlight::ColoroppSensorGeometry geometry{rawWidth, rawHeight, demosaicGeometry.cropX(),
                                                           demosaicGeometry.cropY(), coloroppScale};
    auto lensCorrection =
        lensDistortion ? distortionFor(*lensDistortion, rawWidth, rawHeight) : rawr::post::StillDistortionCorrection{};
    lensCorrection.mirror = lensMirror;
    stage.record(command, resources_.demosaic_->outputImage(frameSlot), resources_.demosaic_->outputView(frameSlot),
                 resources_.demosaic_->clipStateImage(frameSlot), resources_.demosaic_->clipStateView(frameSlot), gains,
                 activeConfig.highlightEnabled, lensCorrection, stagePool, false, activeConfig.highlightMethod,
                 activeConfig.highlightThreshold, activeConfig.highlightCompression,
                 std::max(params.aePostGain * std::exp2(params.exposureEV), 1.0e-6f), shading, rawFrame.cfa, denoise,
                 geometry, rawFrame.cameraToLinearSrgb.data());
    if (dcp) {
        auto& processor = resources_.dcp_[frameSlot];
        if (!processor) processor = std::make_unique<develop::rendered::DcpRenderStage>(
            resources_.context_.physicalDevice(), resources_.context_.device());
        processor->record(command, dcp, rawFrame.cameraToLinearSrgb, dcpWeight1,
            output_.extent_.width, output_.extent_.height, stage.outputView(), stage.sdrOutputView());
    }
    timing.markVideoPostDone(command, frameSlot);
    vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, stagePool, 14);
    if (splitSubmit) command = splitSubmit(command);
    VkImageMemoryBarrier postReady{};
    postReady.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    postReady.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    postReady.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    postReady.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    postReady.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    postReady.image = stage.sdrOutputImage();
    postReady.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0,
                         nullptr, 0, nullptr, 1, &postReady);
    tonemap::TonemapRecordInfo tone{};
    tone.commandBuffer = command;
    tone.input = {stage.sdrOutputView(), VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_LAYOUT_GENERAL, output_.extent_.width,
                  output_.extent_.height};
    tone.output = {output_.views_[imageIndex], output_.outputFormat_, VK_IMAGE_LAYOUT_GENERAL, output_.extent_.width,
                   output_.extent_.height};
    tone.monitor = {monitorEnabled ? resources_.monitor_[frameSlot].view : resources_.dummyMonitor_.view,
                    VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_LAYOUT_GENERAL, (output_.extent_.width + 1u) / 2u,
                    (output_.extent_.height + 1u) / 2u};
    tone.monitorEnabled = monitorEnabled;
    if (stage.coloroppToneRequired() && params.renderTransform == tonemap::RenderTransform::Existing) {
        tone.highlightCompression = rawr::highlight::coloroppToneCompression(activeConfig.highlightCompression);
        tone.highlightExposureGain = rawr::highlight::coloroppToneExposureGain(
            std::max(params.aePostGain * std::exp2(params.exposureEV), 1.0e-6f));
    }
    tone.frameSlot = frameSlot;
    tone.cameraToWorkingColumnMajor3x3 = cameraToAp1.data();
    tone.params = params;
    // Rawr 17U fork: film in video in place of the tonemap; the tonemap if the film can't run this frame.
    if (!filmWanted ||
        !recordFilm(command, frameSlot, imageIndex, stage.sdrOutputView(), rawFrame.cameraToLinearSrgb, params,
                    monitorEnabled))
        resources_.tonemap_->record(tone);
    vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, stagePool, 15);
    resources_.stagePending_[frameSlot] = true;
    if (output_.yuv()) {
        // YUV encoder input: pack the tonemapped frame into the encoder buffer.
        const auto pipSpace = pipEncoding(params);
        output_.recordYuvPack(command, imageIndex, pipSpace[0], pipSpace[1]);
    } else {
        VkImageMemoryBarrier end{};
        end.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        end.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        end.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        end.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        end.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        end.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        end.image = output_.images_[imageIndex];
        end.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0,
                             nullptr, 0, nullptr, 1, &end);
    }
    finishFrame();
}

// Rawr 17U fork: film in video.
void VideoRecorder::setFilm(std::shared_ptr<spektrafilm_native::SpektraFilm> engine,
                            const spektrafilm_native::FilmLook& look, uint32_t fps) {
    if (!engine) freeFilmImages();
    filmBudgetMs_ = 1000.0f / float(fps ? fps : 30u);
    filmLevel_ = filmGovCalm_ = 0;
    filmGovSkip_ = 90;
    filmGovCalmNeeded_ = 40;
    filmGovSinceUp_ = 1 << 20;
    filmGovSumMs_ = 0.0;
    filmGovFrames_ = 0;
    film_ = std::move(engine);
    filmLook_ = look;
    filmLogged_ = false;
    filmFrames_ = 0;
    filmVariantOfSlot_.fill(-1);
    variantFilmMs_.fill(0.0);
    variantTotalMs_.fill(0.0);
    variantFrames_.fill(0);
    lastLoggedVariant_ = -1;
}

void VideoRecorder::freeFilmImages() noexcept {
    const VkDevice device = resources_.context_.device();
    bool any = false;
    for (auto& image : filmOut_) any = any || image.image != VK_NULL_HANDLE;
    if (any && device) vkDeviceWaitIdle(device);
    for (auto* images : {&filmOut_, &filmIn_})
        for (auto& image : *images)
            if (image.image != VK_NULL_HANDLE) rawrcam::vulkan::destroyOwnedImage(device, image);
    filmOut_ = {};
    filmIn_ = {};
    filmScale_.reset();
    filmOutFormat_ = VK_FORMAT_UNDEFINED;
    filmOutExtent_ = {};
    filmBlitChecked_ = filmBlitOk_ = false;
}

// The Spektrafilm engine on one frame: [input] (camera-linear, white-balanced RGBA16F) to [output], both [size].
bool VideoRecorder::runFilmEngine(VkCommandBuffer command, uint32_t frameSlot, VkImageView input, VkImageView output,
                                  VkFormat outputFormat, VkExtent2D size,
                                  const std::array<float, 9>& cameraToLinearSrgb,
                                  const tonemap::TonemapParams& params) {
    spektrafilm_native::SpektraFilmRecordInfo info{};
    info.commandBuffer = command;
    info.input = {input, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_LAYOUT_GENERAL, size.width, size.height};
    info.output = {output, outputFormat, VK_IMAGE_LAYOUT_GENERAL, size.width, size.height};
    info.frameSlot = frameSlot;
    info.look = filmLook_;
    // The look arrives already limited for this recording (videoFilmLook, VideoFilmScale.h). Diffusion runs the
    // realtime path: components blurred on 1/4 and (the widest) 1/16 images, merged at a sigma ratio of 0.3 (about
    // 1% error in the glow's profile), one full-resolution resolve.
    info.diffusionReducedScale = 4u;
    info.diffusionClusterRatio = 0.3f;
    // The film's average GPU time over every 300 frames (10 s at 30 fps), logged as VIDEO_FILM_TIMING.
    const int period = int((filmFrames_ / 300u) % 2u);
    filmVariantOfSlot_[frameSlot] = period;
    if (period != lastLoggedVariant_) {
        if (lastLoggedVariant_ >= 0 && variantFrames_[lastLoggedVariant_] > 0) {
            const auto n = double(variantFrames_[lastLoggedVariant_]);
            __android_log_print(ANDROID_LOG_INFO, "RawrNativeVideo",
                                "VIDEO_FILM_TIMING frames=%u filmMs=%.2f totalMs=%.2f out=%ux%u film=%ux%u level=%d",
                                variantFrames_[lastLoggedVariant_], variantFilmMs_[lastLoggedVariant_] / n,
                                variantTotalMs_[lastLoggedVariant_] / n, output_.extent_.width, output_.extent_.height,
                                size.width, size.height, filmLevel_);
            variantFilmMs_[lastLoggedVariant_] = variantTotalMs_[lastLoggedVariant_] = 0.0;
            variantFrames_[lastLoggedVariant_] = 0;
        }
        lastLoggedVariant_ = period;
    }
    // Rawr 17U fork: in a recording the grain is new on every frame (Paulo, Dec 13: with Animate off it was the same
    // grain on every frame, like dirt on the lens, and on it stepped at 24/s). The engine picks the grain seed from
    // floor(time * 24): one step of 1/24 s per filmed frame.
    info.look.grainAnimate = true;
    info.timeSec = double(filmFrames_) / 24.0;
    // As the live viewfinder: diffusion moves to the reduced-resolution blur sooner.
    info.diffusionDownsampleBias = 4.0f;
    info.look.filmExposureEv = rawrcam::color::filmExposureEv(filmLook_, params.aePostGain, params.exposureEV);
    info.adaptiveTone = {params.adaptiveTone.liftEv, params.adaptiveTone.keyEv, params.adaptiveTone.highlightEv,
                         params.aePostGain};
    std::memcpy(info.sensorToLinearSrgb, cameraToLinearSrgb.data(), sizeof(info.sensorToLinearSrgb));
    try {
        film_->record(info);
    } catch (const std::exception& e) {
        __android_log_print(ANDROID_LOG_WARN, "RawrNativeVideo", "VIDEO_FILM_FALLBACK error=%s", e.what());
        return false;
    }
    return true;
}

bool VideoRecorder::recordFilm(VkCommandBuffer command, uint32_t frameSlot, uint32_t imageIndex, VkImageView input,
                               const std::array<float, 9>& cameraToLinearSrgb, const tonemap::TonemapParams& params,
                               bool monitorEnabled) {
    if (!film_ || frameSlot >= filmOut_.size() || imageIndex >= output_.images_.size()) return false;
    const VkExtent2D extent = output_.extent_;
    // The engine runs at about 1536x864 and VideoFilmScale brings the film back to full size (VideoFilmScale.h).
    const bool half = filmReducedSize(extent.width, extent.height);
    const VkExtent2D filmExtent = half ? videoFilmExtent(extent.width, extent.height, filmLook_) : extent;
    // 10-bit recordings get a half-float film frame (no 8-bit steps in the gradients), 8-bit ones RGBA8 - but at half
    // size always half-float (the way back to full size reads and writes RGBA16F).
    const VkFormat outFormat = !half && output_.outputFormat_ == VK_FORMAT_R8G8B8A8_UNORM
                                   ? VK_FORMAT_R8G8B8A8_UNORM
                                   : VK_FORMAT_R16G16B16A16_SFLOAT;
    const VkPhysicalDevice physical = resources_.context_.physicalDevice();
    const VkDevice device = resources_.context_.device();
    if (!filmBlitChecked_) {
        filmBlitChecked_ = true;
        VkFormatProperties src{}, dst{}, mon{};
        vkGetPhysicalDeviceFormatProperties(physical, outFormat, &src);
        vkGetPhysicalDeviceFormatProperties(physical, output_.outputFormat_, &dst);
        vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM, &mon);
        filmBlitOk_ = (src.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) &&
                      (dst.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT) &&
                      (mon.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT);
        __android_log_print(ANDROID_LOG_INFO, "RawrNativeVideo", "VIDEO_FILM_BLIT ok=%d film=%d encoder=%d",
                            filmBlitOk_ ? 1 : 0, int(outFormat), int(output_.outputFormat_));
    }
    if (!filmBlitOk_) return false;
    if (filmOutFormat_ != outFormat || filmOutExtent_.width != extent.width || filmOutExtent_.height != extent.height) {
        for (auto* images : {&filmOut_, &filmIn_})
            for (auto& image : *images)
                if (image.image != VK_NULL_HANDLE) rawrcam::vulkan::destroyOwnedImage(device, image);
        std::vector<VkImageMemoryBarrier> init;
        const auto make = [&](rawrcam::vulkan::OwnedImage& image, VkExtent2D size, VkFormat format,
                              VkImageUsageFlags usage) {
            image = rawrcam::vulkan::createOwnedImage(physical, device, size.width, size.height, format, usage);
            // First use: UNDEFINED -> GENERAL for the shader writes.
            VkImageMemoryBarrier b{};
            b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            b.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = image.image;
            b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            init.push_back(b);
        };
        for (uint32_t i = 0; i < filmOut_.size(); ++i) {
            make(filmOut_[i], filmExtent, outFormat, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
            if (!half) continue;
            make(filmIn_[i], filmExtent, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT);
        }
        if (half && !filmScale_)
            filmScale_ =
                std::make_unique<VideoFilmScale>(device, output_.outputFormat_ == VK_FORMAT_A2B10G10R10_UNORM_PACK32);
        filmOutFormat_ = outFormat;
        filmOutExtent_ = extent;
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0,
                             nullptr, 0, nullptr, uint32_t(init.size()), init.data());
    }
    auto& out = filmOut_[frameSlot];
    // This slot's previous frame was blitted out (transfer read) before the film writes it again.
    VkImageMemoryBarrier reuse{};
    reuse.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    reuse.oldLayout = reuse.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    reuse.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
    reuse.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    reuse.srcQueueFamilyIndex = reuse.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    reuse.image = out.image;
    reuse.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    // At half size the slot's half input is rewritten too (last read by this slot's previous frame's way back up).
    std::array<VkImageMemoryBarrier, 2> reuses{reuse, reuse};
    uint32_t reuseCount = 1;
    if (half) reuses[reuseCount++].image = filmIn_[frameSlot].image;
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, reuseCount, reuses.data());
    const auto computeToCompute = [&](VkImage image) {
        VkImageMemoryBarrier b = reuse;
        b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        b.image = image;
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0,
                             nullptr, 0, nullptr, 1, &b);
    };
    // The governor's size for this frame (the engine records any size up to its own).
    static constexpr float kFilmLevels[] = {1.0f, 0.857f, 0.714f, 0.571f};
    VkExtent2D runExtent = filmExtent;
    if (half && filmLevel_ > 0)
        runExtent = {(uint32_t(float(filmExtent.width) * kFilmLevels[filmLevel_]) + 1u) & ~1u,
                     (uint32_t(float(filmExtent.height) * kFilmLevels[filmLevel_]) + 1u) & ~1u};
    if (half) {
        filmScale_->recordDown(command, frameSlot, input, filmIn_[frameSlot].view, extent.width, extent.height,
                               runExtent.width, runExtent.height);
        computeToCompute(filmIn_[frameSlot].image);
    }

    if (!runFilmEngine(command, frameSlot, half ? filmIn_[frameSlot].view : input, out.view, outFormat, runExtent,
                       cameraToLinearSrgb, params))
        return false;

    auto add = [](VkImageMemoryBarrier& b, VkImage image, VkAccessFlags src, VkAccessFlags dst) {
        b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.oldLayout = b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.srcAccessMask = src;
        b.dstAccessMask = dst;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    };
    if (half) {
        // Back to full size straight into the encoder's image (no full-size copy, no blit).
        std::array<VkImageMemoryBarrier, 2> up{};
        add(up[0], out.image, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
        add(up[1], output_.images_[imageIndex], VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
            VK_ACCESS_SHADER_WRITE_BIT);
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0,
                             nullptr, 0, nullptr, uint32_t(up.size()), up.data());
        filmScale_->recordUp(command, frameSlot, input, filmIn_[frameSlot].view, out.view,
                             output_.views_[imageIndex], extent.width, extent.height, runExtent.width,
                             runExtent.height);
        VkImageMemoryBarrier done{};
        add(done, output_.images_[imageIndex], VK_ACCESS_SHADER_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0,
                             nullptr, 0, nullptr, 1, &done);
    }
    // Film frame -> encoder image (1080p) and monitor, then back to compute for the YUV pack / the viewfinder.
    std::array<VkImageMemoryBarrier, 3> pre{};
    uint32_t preCount = 0;
    add(pre[preCount++], out.image, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    if (!half)
        add(pre[preCount++], output_.images_[imageIndex], VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    if (monitorEnabled)
        add(pre[preCount++], resources_.monitor_[frameSlot].image, VK_ACCESS_SHADER_WRITE_BIT,
            VK_ACCESS_TRANSFER_WRITE_BIT);
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr,
                         0, nullptr, preCount, pre.data());
    VkImageBlit blit{};
    blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = {int32_t(runExtent.width), int32_t(runExtent.height), 1};
    blit.dstSubresource = blit.srcSubresource;
    blit.dstOffsets[1] = blit.srcOffsets[1];
    if (!half)
        vkCmdBlitImage(command, out.image, VK_IMAGE_LAYOUT_GENERAL, output_.images_[imageIndex],
                       VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_NEAREST);
    if (monitorEnabled) {
        // The viewfinder is half size: from the half-size film frame itself when the film ran at half size.
        blit.dstOffsets[1] = {int32_t((extent.width + 1u) / 2u), int32_t((extent.height + 1u) / 2u), 1};
        vkCmdBlitImage(command, out.image, VK_IMAGE_LAYOUT_GENERAL, resources_.monitor_[frameSlot].image,
                       VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_LINEAR);
    }
    std::array<VkImageMemoryBarrier, 2> post{};
    uint32_t postCount = 0;
    if (!half)
        add(post[postCount++], output_.images_[imageIndex], VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    if (monitorEnabled)
        add(post[postCount++], resources_.monitor_[frameSlot].image, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_SHADER_WRITE_BIT);
    if (postCount)
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0,
                             nullptr, 0, nullptr, postCount, post.data());
    ++filmFrames_;
    return true;
}
}  // namespace rawrcam::video
