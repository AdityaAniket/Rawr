// Adapts narrow frame ports to session-owned domain collaborators.

#include <android/log.h>
#include <sys/system_properties.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "camera/FullSizeSignal.h"
#include "capture/multiframe/BracketExposure.h"
#include "color/AePostGainCurve.h"
#include "camera/NativeCameraController.h"
#include "color/AutoKeyExposure.h"
#include "color/LumaScene.h"
#include "develop/render/DynamicRangeStage.h"
#include "image_scopes/types.h"
#include "imaging/LoficGrab.h"
#include "imaging/LoficExposureReference.h"
#include "session/SessionEngine.h"
#include "tonemap/TonemapMath.h"
#include "geometry/StabilizerTuning.h"

namespace rawrcam::session {
namespace {
// Rawr 17U fork: added to auto exposure in Video, EV (see its use). debug.rawr.video_lift: hundredths of an EV, to compare.
float videoLift() noexcept {
    char value[PROP_VALUE_MAX] = {};
    if (__system_property_get("debug.rawr.video_lift", value) <= 0) return 0.3f;
    return std::clamp(float(std::atoi(value)) * 0.01f, -1.0f, 1.0f);
}
// Rawr 17U fork: RAWR 17U LUMA's hold on a bright view, in Video (luma17u::videoHighlightsCut). debug.rawr.video_highlights:
// percent of a photo's (0 = off, 100 by default); debug.rawr.video_highlights_ev: hundredths of an EV given back to the
// middle tones where all of it applies (30 by default).
float videoHighlightsShare() noexcept {
    char value[PROP_VALUE_MAX] = {};
    if (__system_property_get("debug.rawr.video_highlights", value) <= 0) return 1.0f;
    return std::clamp(float(std::atoi(value)) * 0.01f, 0.0f, 2.0f);
}
float videoHighlightsEv() noexcept {
    char value[PROP_VALUE_MAX] = {};
    if (__system_property_get("debug.rawr.video_highlights_ev", value) <= 0) return 0.3f;
    return std::clamp(float(std::atoi(value)) * 0.01f, 0.0f, 1.0f);
}
// Rawr 17U fork: RAWR 17U LUMA's open-sun lift in Video (luma17u::videoOpenSunLiftEv). debug.rawr.video_open_sun: hundredths
// of an EV at most (0 = off, a photo's 80 by default).
float videoOpenSunMostEv() noexcept {
    char value[PROP_VALUE_MAX] = {};
    if (__system_property_get("debug.rawr.video_open_sun", value) <= 0) return rawrcam::color::luma17u::k17uBrightLiftEv;
    return std::clamp(float(std::atoi(value)) * 0.01f, 0.0f, 1.5f);
}
}  // namespace

SessionFrameCallbacks::SessionFrameCallbacks(SessionEngine* engine) : engine_(engine) {}

void SessionFrameCallbacks::postDiagnostic(const std::string& line) { engine_->appendDiagnostic(line); }

std::string SessionFrameCallbacks::nightProbe() const {
    NightProbe p;
    {
        std::lock_guard<std::mutex> lock(probeMutex_);
        p = probe_;
    }
    if (!p.valid) return "{\"valid\":false}";
    timespec now{};
    clock_gettime(CLOCK_BOOTTIME, &now);
    const double nowNs = double(now.tv_sec) * 1e9 + double(now.tv_nsec);
    const double ageMs = std::max(0.0, (nowNs - double(p.timestampNs)) / 1e6);
    char buf[256];
    std::snprintf(buf, sizeof buf,
                  "{\"valid\":true,\"ageMs\":%.0f,\"shutterNs\":%.0f,\"iso\":%.1f,\"keyEv\":%.4f,\"p90Ev\":%.4f,"
                  "\"clipEv\":%.4f}",
                  ageMs, p.shutterNs, p.iso, double(p.keyEv), double(p.p90Ev), double(p.clipEv));
    return buf;
}
void SessionFrameCallbacks::observePreviewBlackFloor(const metadata::FrameMetadataSnapshot& frame,
                                                       const std::optional<std::array<float, 4>>& floor) {
    if (auto* controller = engine_->cameraControls_.controller()) controller->observePreviewBlackFloor(frame, floor);
}
void SessionFrameCallbacks::postAudit(const std::string& line) { engine_->recordPipelineAuditLine(line); }
void SessionFrameCallbacks::notifySwapchainOutOfDate() {
    {
        engine_->recreateSwapchainAfterOutOfDate();
    }
}
void SessionFrameCallbacks::finalizeDetachedStill() {
    {
        engine_->finalizeDeferredSurfaceDetach();
    }
}

namespace {
// Realized exposure (shutter ns x request-coordinate ISO) of a delivered frame.
// AE OFF frames carry the exact request; Camera2 AE frames convert the
// reported ISO through the learned coordinate ratio.
struct RawrFrameExposure {
    double shutterNs = 0.0, iso = 0.0;
    [[nodiscard]] double logExposure() const { return std::log2(shutterNs * iso); }
};
std::optional<RawrFrameExposure> rawrFrameExposure(const rawrcam::metadata::FrameMetadataSnapshot& m,
                                                   double reportedPerRequest) {
    constexpr int32_t kAeModeOff = 0;
    RawrFrameExposure e;
    e.shutterNs = double(m.exposureTimeNs > 0 ? m.exposureTimeNs : m.requestedExposureTimeNs.value_or(0));
    if (m.aeMode == kAeModeOff && m.requestedSensitivity && *m.requestedSensitivity > 0) {
        e.iso = *m.requestedSensitivity;
        // The HAL may deliver less than asked (past the sensor mode's real
        // range); its report, in the request coordinate, says so.
        if (m.sensitivity > 0 && reportedPerRequest > 0.0)
            e.iso = std::min(e.iso, double(m.sensitivity) / reportedPerRequest * 1.02);
    } else if (m.sensitivity > 0)
        e.iso = double(m.sensitivity) / (reportedPerRequest > 0.0 ? reportedPerRequest : 1.0);
    if (!(e.shutterNs > 0.0) || !(e.iso > 0.0)) return std::nullopt;
    return e;
}
}  // namespace

// Share of the Matrix key the focus area takes, in EV. Tuning:
// `adb shell setprop debug.rawr.ae_focus_share 0..100` (percent; read once
// per process).
static float rawrAeFocusShare() {
    static const float share = [] {
        char value[PROP_VALUE_MAX]{};
        if (__system_property_get("debug.rawr.ae_focus_share", value) > 0)
            return std::clamp(float(std::atoi(value)), 0.0f, 100.0f) / 100.0f;
        return 0.4f;
    }();
    return share;
}

using namespace rawrcam::color::luma17u;  // the RAWR 17U LUMA look's values

static int loficFramesSetting() {
    static std::atomic<uint32_t> calls{0};
    static std::atomic<int> cached{4};
    if ((calls.fetch_add(1, std::memory_order_relaxed) % 60u) == 0u) {
        char value[PROP_VALUE_MAX]{};
        int frames = 4;
        if (__system_property_get("debug.rawr.lofic_frames", value) > 0) frames = std::atoi(value);
        cached.store(std::clamp(frames, 1, 8), std::memory_order_relaxed);
    }
    return cached.load(std::memory_order_relaxed);
}

static bool loficGuidedSetting() {
    static std::atomic<uint32_t> calls{0};
    static std::atomic<bool> cached{true};
    if ((calls.fetch_add(1, std::memory_order_relaxed) % 60u) == 0u) {
        char value[PROP_VALUE_MAX]{};
        cached.store(!(__system_property_get("debug.rawr.lofic_guided", value) > 0 && value[0] == '0'),
                     std::memory_order_relaxed);
    }
    return cached.load(std::memory_order_relaxed);
}

static int64_t steadyClockNowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

bool SessionFrameCallbacks::selectRawrAeLocked(std::uint64_t generation) {
    if (generation == rawrAeCameraGeneration_) return true;
    // LOFIC's own exposure state belongs to the camera it metered: another camera starts it over. Here, where the
    // camera changes: postGainFor (the render) switches before updateRawrAe sees the frame.
    if (loficAe_.primed()) loficAe_.reset();
    loficPreviewIso_.reset();
    loficNormal_.reset();
    auto found = std::find_if(rawrAeStash_.begin(), rawrAeStash_.end(),
                              [generation](const auto& e) { return e.first == generation; });
    std::unique_ptr<rawrcam::color::rawr_ae::Controller> next;
    if (found != rawrAeStash_.end()) {
        next = std::move(found->second);
        rawrAeStash_.erase(found);
    }
    if (rawrAeCameraGeneration_ != 0 && rawrAe_->primed()) {
        rawrAeStash_.emplace_back(rawrAeCameraGeneration_, std::move(rawrAe_));
        constexpr std::size_t kStashed = 3;  // the parked lenses, and one left from a restart at most
        if (rawrAeStash_.size() > kStashed) rawrAeStash_.erase(rawrAeStash_.begin());
    }
    const bool kept = next != nullptr;
    rawrAe_ = kept ? std::move(next) : std::make_unique<rawrcam::color::rawr_ae::Controller>();
    rawrAeCameraGeneration_ = generation;
    return kept;
}

bool SessionFrameCallbacks::rawrAeEngaged() const {
    const auto* controller = engine_->cameraControls_.controller();
    return controller && controller->rawrAeContext().engaged;
}

bool SessionFrameCallbacks::rawrAeSettled() const {
    std::lock_guard<std::mutex> lock(rawrAeMutex_);
    return rawrAe_->settled();
}

double SessionFrameCallbacks::rawrAePendingEv() const {
    std::lock_guard<std::mutex> lock(rawrAeMutex_);
    return rawrAe_->pendingEv();
}

std::optional<double> SessionFrameCallbacks::lensAgeMs() const {
    const auto* controller = engine_->cameraControls_.controller();
    if (!controller) return std::nullopt;
    const auto generation = controller->rawrAeContext().generation;
    std::lock_guard<std::mutex> lock(rawrAeMutex_);
    if (firstFrameGeneration_ == 0) return std::nullopt;
    if (generation != 0 && generation != firstFrameGeneration_) return -1.0;
    if (!firstFrameAt_) return std::nullopt;
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - *firstFrameAt_).count();
}

// Rawr 17U fork (Dec 25): each lens switch, once, on the 17 Ultra's lenses with Rawr AE.
bool SessionFrameCallbacks::wantsFirstFrameMeter(const rawrcam::metadata::FrameMetadataSnapshot& metadata) {
    static const bool nezha = [] {
        char device[PROP_VALUE_MAX]{};
        __system_property_get("ro.product.device", device);
        return std::strcmp(device, "nezha") == 0;
    }();
    if (!nezha || !metadata.cameraContext) return false;
    const auto generation = metadata.cameraContext->cameraContextGeneration;
    std::lock_guard<std::mutex> lock(rawrAeMutex_);
    if (generation == 0 || generation == firstFrameGeneration_) return false;
    const auto* controller = engine_->cameraControls_.controller();
    if (!controller) return false;
    const auto context = controller->rawrAeContext();
    if ((context.generation != 0 && generation != context.generation) || metadata.loficExposureTransient ||
        (metadata.optimizedStillRequestId && *metadata.optimizedStillRequestId != 0))
        return false;
    const bool first = firstFrameGeneration_ == 0;
    firstFrameGeneration_ = generation;
    if (!first) firstFrameAt_ = std::chrono::steady_clock::now();
    return !first && context.engaged && !rawrcam::imaging::LoficGrab::instance().active();
}

void SessionFrameCallbacks::firstFrameMetered(const image_scopes::SceneExposureStatsData& stats, float clipLuma,
                                              const rawrcam::metadata::FrameMetadataSnapshot& metadata,
                                              std::uint64_t timestampNs) {
    if (!(clipLuma > 0.0f) || stats.sampleCount == 0) return;
    std::optional<double> before, matched;
    {
        std::lock_guard<std::mutex> lock(rawrAeMutex_);
        (void)selectRawrAeLocked(metadata.cameraContext->cameraContextGeneration);
        if (rawrAe_->last()) before = rawrAe_->last()->targetLogExposure;
        rawrAe_->restartMeter();
        const auto* controller = engine_->cameraControls_.controller();
        const auto exposure = controller ? rawrFrameExposure(metadata, controller->rawrAeContext().reportedPerRequest) : std::nullopt;
        const auto mean = rawrcam::camera::histogramMeanEv(stats.weightedBins, clipLuma);
        if (exposure && mean)
            if (const auto handover = rawrcam::camera::LensHandoverNote::instance().get();
                const auto target = rawrcam::camera::matchedTarget(
                    shownExposure_, handover,
                    metadata.cameraContext->cameraContextGeneration, timestampNs, *mean - exposure->logExposure())) {
                rawrAe_->startFrom(*target, timestampNs, {}, handover.stepEv ? 1'000'000'000ULL : 0);
                matched = *target;
            }
    }
    updateRawrAe(&stats, clipLuma, 1.0f, metadata, timestampNs);
    std::lock_guard<std::mutex> lock(rawrAeMutex_);
    const auto& last = rawrAe_->last();
    if (matched)
        __android_log_print(ANDROID_LOG_INFO, "RawrAe", "RAWR_AE_HANDOVER lens=%s start=%.2f ownNeedsEv=%.2f",
                            metadata.cameraContext->lensId.c_str(), *matched, rawrAe_->pendingEv());
    __android_log_print(ANDROID_LOG_INFO, "RawrAe",
                        "RAWR_AE_FIRST_FRAME lens=%s samples=%u oldTargetOffEv=%.2f targetEv=%.2f shutterNs=%lld iso=%d",
                        metadata.cameraContext->lensId.c_str(), stats.sampleCount,
                        before && last ? *before - last->targetLogExposure : 0.0, last ? last->targetLogExposure : 0.0,
                        (long long)metadata.exposureTimeNs, metadata.sensitivity);
}

void SessionFrameCallbacks::updateRawrAe(const image_scopes::SceneExposureStatsData* stats, float clipLuma,
                                         float meterScale, const rawrcam::metadata::FrameMetadataSnapshot& metadata,
                                         std::uint64_t timestampNs) {
    namespace ae = rawrcam::color::rawr_ae;
    namespace lae = rawrcam::imaging::lofic_ae;
    auto* controller = engine_->cameraControls_.controller();
    if (!controller) return;
    const auto context = controller->rawrAeContext();
    videoMode_.store(context.video, std::memory_order_relaxed);
    // Night Astro's probe (Dec 9): every viewfinder frame's brightness, also when rawr AE isn't running (Night sets
    // a manual exposure; the viewfinder runs it at 1/5 s with the ISO raised for the rest).
    if (stats && clipLuma > 0.0f && !(metadata.optimizedStillRequestId && *metadata.optimizedStillRequestId != 0)) {
        if (const auto e = rawrFrameExposure(metadata, context.reportedPerRequest)) {
            const auto key = rawrcam::color::sceneKeyEv(stats->weightedBins);
            const auto p90 = rawrcam::color::scenePercentileEv(stats->weightedBins, 0.9f);
            if (key && p90) {
                std::lock_guard<std::mutex> probeLock(probeMutex_);
                probe_ = NightProbe{timestampNs, e->shutterNs, e->iso, *key, *p90, std::log2(clipLuma), true};
            }
        }
    }
    std::lock_guard<std::mutex> lock(rawrAeMutex_);
    // A different camera (lens switch, session rebuild) starts over from its first frame.
    const std::uint64_t generation = metadata.cameraContext ? metadata.cameraContext->cameraContextGeneration : 0;
    if (!context.engaged) {
        if (rawrAe_->primed()) rawrAe_->reset();
        rawrAeStash_.clear();
        lastShownResidualEv_.reset();  // audit 9: an old lift on the first frames after A comes back
        if (loficAe_.primed()) loficAe_.reset();
        loficPreviewIso_.reset();
        loficNormal_.reset();
        rawrAeCameraGeneration_ = generation;
        setSceneTone(0.0f, 0.0f, 0.0f, 0.0f, timestampNs);
        setDayBlue(0.0f, false, 0.0);
        return;
    }
    // Held for a ladder capture (Ed's Bracket): neither the filter nor the request moves.
    if (rawrAeHold_.load(std::memory_order_relaxed)) return;
    // One-shot bracket/probe exposures say nothing about the repeating scene (and a late one from another lens must not
    // switch the controller in use, nor push a parked lens's out of the stash).
    if (!stats || !(clipLuma > 0.0f) || metadata.loficExposureTransient ||
        (metadata.optimizedStillRequestId && *metadata.optimizedStillRequestId != 0))
        return;
    (void)selectRawrAeLocked(generation);
    const auto exposure = rawrFrameExposure(metadata, context.reportedPerRequest);
    if (!exposure) return;
    const bool loficActive = rawrcam::imaging::LoficGrab::instance().active();
    const bool loficPhoto = loficActive && !context.video;
    ae::Settings settings;
    settings.enabled = true;
    settings.mode = ae::Mode(std::clamp(context.mode, 0, 2));
    settings.night = ae::nightLookFromId(context.config.nightLook);
    settings.balanceEv = context.config.balanceEv;
    settings.lockedShutterNs = context.lockedShutterNs;
    settings.lockedIso = context.lockedIso;
    settings.flickerPeriodNs = context.flickerPeriodNs;
    // HDR+ Bracketed: Rawr AE already underexposes the sensor by what the highlights need, up to settings.headroomEv
    // (1 EV by default). The bracket's ZSL Underexposure setting raises that ceiling for stills, so a scene like a
    // bright window gets the headroom it needs; the viewfinder and photo gain lift it back as usual (residual gain).
    if (const float bracketFloorEv = engine_->hdrHeadroomMaxEv(); bracketFloorEv < 0.0f && !context.video) {
        // Low light: every EV of headroom is an EV of shadow noise (the lift amplifies it, and the merge only averages
        // it down by about 2 EV), so the ceiling eases from the setting to kLowLightCeilingEv over two stops once the
        // exposure Rawr AE aims for passes 1/50 s at ISO 1600 (the same thresholds the Camera2 AE meter uses).
        constexpr double kLowLightBegin = 20e6 * 1600.0;  // ns x ISO
        constexpr float kLowLightCeilingEv = 1.5f;
        float ceilingEv = -bracketFloorEv;
        if (ceilingEv > kLowLightCeilingEv) {
            const double aimLog = rawrAe_->last() ? rawrAe_->last()->targetLogExposure : exposure->logExposure();
            const float t = std::clamp(float((aimLog - std::log2(kLowLightBegin)) * 0.5), 0.0f, 1.0f);
            ceilingEv += (kLowLightCeilingEv - ceilingEv) * t;
        }
        settings.headroomEv = std::max(settings.headroomEv, ceilingEv);
    }
    const bool daylight17u = context.config.tuned17u && context.config.metering == 0 && !context.spotActive &&
                             !context.video && !loficActive;
    if (daylight17u && multiframeEnabled() && metadata.aperture.value_or(99.0f) < k17uMainMaxAperture) {
        settings.extraHeadroomEv = k17uExtraHeadroomEv;
        settings.dimHeadroomEv = k17uDimHeadroomEv;
    }
    // S: the user's shutter, up to what the sensor can do (not the handheld cap).
    const int64_t shutterMax =
        settings.mode == ae::Mode::ShutterPriority ? std::max(context.shutterMaxNs, context.sensorShutterMaxNs)
                                                   : context.shutterMaxNs;
    settings.limits = ae::Limits{context.isoMin,       context.isoMax, context.isoAnalogMax,
                                 context.shutterMinNs, shutterMax,     std::min(context.shutterStartNs, shutterMax),
                                 context.config.maxDigitalGainEv};
    ae::FrameObservation f{stats->weightedBins, std::log2(clipLuma), exposure->logExposure(), exposure->shutterNs,
                           exposure->iso, metadata.aperture.value_or(0.0f), timestampNs};
    static_assert(image_scopes::kSceneChannelClip == ae::kChannelClip);
    f.channelBins = stats->channelBins;
    if (!context.spotActive) {
        const auto dark = rawrcam::color::scenePercentileEv(stats->weightedBins, 0.15f);
        const auto middle = rawrcam::color::scenePercentileEv(stats->weightedBins, 0.5f);
        const auto bright = rawrcam::color::scenePercentileEv(stats->weightedBins, 0.85f);
        const float at = float(exposure->logExposure());
        if (dark && middle && bright) controller->setSceneTones(*dark - at, *middle - at, *bright - at);
    }
    const float scaleEv = lae::applyMergedMeterScale(f, loficActive ? meterScale : 1.0f);
    // A spot's bins cover the tapped area only; the night look judges the frame.
    if (context.spotActive) f.frameLogMeanEv = image_scopes::sceneFrameLogMeanEv(*stats);
    // Matrix leans its key toward the focus area (empty bins when there is none).
    if (!context.spotActive && context.config.metering == 0) {
        f.focusBins = stats->focusBins;
        f.focusShare = rawrAeFocusShare();
    }
    // A tapped spot meters with the default highlight handling.
    auto meterPolicy = context.spotActive ? ae::MeterPolicy{} : ae::meterPolicyFor(context.config.metering);
    if (daylight17u) {
        applyPolicy(meterPolicy, multiframeEnabled(), develop::rendered::viewfinderBaseRange.load(std::memory_order_relaxed));
    }
    lae::adjustLoficMeterPolicy(meterPolicy, settings, scaleEv, loficPhoto && !context.spotActive);
    // A still grab or shutter override is temporary. Pause before reading the live meter so frames
    // during a multi-frame capture never reset loficAe_, drive the filter, or overwrite the repeating request.
    if (loficPhoto && (rawrcam::imaging::LoficGrab::instance().captureExposure().first > 0 ||
                       rawrcam::imaging::LoficGrab::instance().wanted()))
        return;
    const bool live = loficPhoto && !context.spotActive &&
                      rawrcam::imaging::LoficGrab::instance().exposureIntent().liveMeterEnabled;
    const int64_t monoNow = loficPhoto ? steadyClockNowNs() : 0;
    auto meter = live ? rawrcam::imaging::LoficGrab::instance().latestMeterSample(monoNow) : std::nullopt;
    // Without the root module the 2304-row mode has no usable Short. Use one
    // freshness window for both targets, allowing for delayed results.
    if (meter && (meter->rows < 3072u || std::abs(meter->timestampNs - int64_t(timestampNs)) > 500'000'000LL))
        meter.reset();
    const double reportedPerRequest = context.reportedPerRequest > 0.0 ? context.reportedPerRequest : 1.0;
    // Fallback only when GPU viewfinder merge is off (scaleEv == 0) and Highlight clips at Long white.
    if (meter && scaleEv <= 0.0f && meterPolicy.highlightPriority && ae::binsPopulated(f.channelBins)) {
        meterPolicy.clippedOverEv = lae::highlightExcessEv(*meter, f.shutterNs, f.iso, ae::kChannelClip,
                                                          meterPolicy.clippedOverEv, reportedPerRequest);
    }
    if (!meter && loficAe_.primed()) loficAe_.reset();
    // Video upstream: the Slow filter. Rawr 17U fork, responsive video AE (Stabilisation lab, debug.rawr.video_ae_fast):
    // the user's speed, and the sensor leads a darkening so highlights do not clip during the fade.
    const bool responsiveVideo = context.video && rawrcam::geometry::stabilizerTuning().videoAeResponsive;
    auto filterPolicy = ae::filterPolicyForSpeed(context.video && !responsiveVideo ? 0 : context.config.speed);
    filterPolicy.sensorLeadsDarkening = responsiveVideo;
    // Only the lens in use asks for an exposure: a frame still in flight from the lens just left meters its own
    // controller (kept for its return) but must not set the new lens's exposure.
    // Rawr 17U fork: Ed's #249 reads a recording's picture right, 0 to 0.5 EV lighter than before (about 0.3 on the 17U), so
    // recordings would come out that much darker. This keeps their brightness, and gives the viewfinder before REC the same.
    // On the key, before the highlight guard: the misreading left green right, so in a scene with strong highlights the
    // guard took nearly all of it back (Dec 30, 14:45 and 14:49: added after the guard, 0.3 EV lighter than before).
    const float videoLiftEv = context.video ? videoLift() : 0.0f;
    if (videoLiftEv != 0.0f) {
        meterPolicy.targetKey *= std::exp2(videoLiftEv);
        meterPolicy.linearMeanTarget *= std::exp2(videoLiftEv);
    }
    // RAWR 17U LUMA in Video, not in LOG (CaptureSettingsSync.kt).
    const bool videoLuma =
        context.video && context.config.tuned17u && context.config.metering == 0 && !context.spotActive && !loficActive;
    if (videoLuma)
        meterPolicy.brightLiftEv = rawrcam::color::luma17u::videoOpenSunLiftEv(videoOpenSunMostEv(), sceneHighlightsCut_);
    const float videoBackEv =
        context.video && sceneHighlightsCut_ > 0.0f
            ? videoHighlightsEv() * std::min(1.0f, sceneHighlightsCut_ / ae::kViewHighlightsMost) : 0.0f;
    if (const auto step = rawrAe_->update(f, settings, context.userEv + videoBackEv, meterPolicy, filterPolicy);
        step && (generation == 0 || context.generation == 0 || generation == context.generation)) {
        if (const auto mean = rawrcam::camera::histogramMeanEv(stats->weightedBins, clipLuma); mean && generation != 0 && !loficActive)
            shownExposure_ = {generation, timestampNs, *mean - exposure->logExposure(), step->targetLogExposure};
        const float sceneBaseRange = develop::rendered::viewfinderBaseRange.load(std::memory_order_relaxed);
        const SceneTone look = sceneTone(step->metered, meterPolicy, sceneBaseRange);
        setDayBlue(daylight17u ? look.blue : 0.0f, daylight17u,
                   sceneToneNs_ && timestampNs > sceneToneNs_ ? double(timestampNs - sceneToneNs_) * 1e-9 : 1.0);
        if (context.video) {
            const float share = videoLuma ? videoHighlightsShare() : 0.0f;
            setVideoSceneTone(share > 0.0f ? share * rawrcam::color::luma17u::videoHighlightsCut(
                                                         f, settings.night, step->headroomEv, sceneBaseRange)
                                           : 0.0f, timestampNs);
        } else {
            setSceneTone(daylight17u ? look.shadows : 0.0f, look.rangeCut, look.highlightsCut, look.blacksEv, timestampNs);
        }
        // Rawr 17U fork: about every 2 s, what the meter saw, to read a photo's exposure from the log.
        if ((rawrAeLogCounter_++ % 60u) == 0u)
            __android_log_print(ANDROID_LOG_INFO, "RawrAe",
                                "RAWR_AE_METER mode=%d metering=%d spot=%d focusArea=%d video=%d ev100=%.1f needEv=%.2f "
                                "guardEv=%.2f headroomEv=%.2f userEv=%.2f t=%lldus iso=%d tuned17u=%d brightLiftEv=%.2f recoverEv=%.2f shadows=%.0f "
                                "rangeCut=%.2f dimLiftEv=%.2f dimOverEv=%.2f peakNeedEv=%.2f highlights=-%.0f blacks=-%.2f brightOverEv=%.2f brightTenthEv=%.2f baseRange=%.2f darkTenthEv=%.2f cloudy=%.2f videoLiftEv=%.2f",
                                context.mode, context.config.metering, context.spotActive ? 1 : 0,
                                context.focusArea ? 1 : 0, context.video ? 1 : 0, double(step->metered.sceneEv100),
                                step->metered.highlightNeedEv, double(step->metered.guardEv), double(step->headroomEv),
                                double(context.userEv), (long long)(step->request.shutterNs / 1000), step->request.iso,
                                daylight17u ? 1 : 0, double(step->metered.brightLiftEv),
                                double(step->metered.guardRecoverEv), double(sceneShadows_), double(sceneRangeCut_),
                                double(step->metered.dimLiftEv), double(step->metered.dimOverEv),
                                double(step->metered.peakNeedEv), double(sceneHighlightsCut_), double(sceneBlacks_), double(step->metered.brightOverEv),
                                double(step->metered.brightTenthEv), double(sceneBaseRange), double(step->metered.darkTenthEv), double(step->metered.cloudy),
                                double(videoLiftEv));
        int64_t normalNs = 0;
        if (loficPhoto && !context.spotActive && settings.mode != ae::Mode::ShutterPriority) {
            normalNs = lae::normalShutter(step->metered, settings, loficNormal_, timestampNs, filterPolicy);
            rawrcam::imaging::LoficGrab::instance().noteNormalShutterNs(normalNs, monoNow);
        } else if (loficNormal_.primed()) {
            loficNormal_.reset();
        }
        if (meter) {
            // Live samples carry Camera2 result ISO. The solver requests use request ISO while sensor physics
            // convert back via reportedPerRequest.
            meter->iso = std::max(1, int(std::lround(meter->iso / reportedPerRequest)));
            const auto [isoMinReq, isoMaxReq] =
                lae::clampRequestIsoRange(context.isoMin, context.isoAnalogMax, reportedPerRequest);
            lae::SolveConfig lcfg;
            lcfg.mode = lae::Mode(std::clamp(context.mode, 0, 2));
            lcfg.shutterMinNs = std::max<int64_t>(20'000, context.shutterMinNs);
            // Auto/I use the configured ceiling. S uses the user's locked shutter up to the viewfinder limit.
            lcfg.shutterMaxNs = shutterMax;
            lcfg.normalShutterNs = normalNs;
            lcfg.maxShutterDropEv = lae::maxShutterDropEvForMetering(context.config.metering);
            lcfg.reportedPerRequest = reportedPerRequest;
            lcfg.lockedShutterNs = context.lockedShutterNs;
            lcfg.lockedIso = context.lockedIso;
            lcfg.isoMin = isoMinReq;
            lcfg.isoMax = isoMaxReq;
            lcfg.flickerPeriodNs = context.flickerPeriodNs;
            lcfg.frames = loficFramesSetting();
            lcfg.guidedMerge = loficGuidedSetting();
            const auto lsol = loficAe_.update(*meter, lcfg, timestampNs);
            // The active Rawr AE metering mode sets the displayed target; the LOFIC repeating request
            // uses paired Long+Short metering to pick the optimal physical shutter and analog ISO.
            controller->setRawrAeRequest(lsol.shutterNs, lsol.iso);
            if ((loficAeLogCounter_++ % 60u) == 0u) {
                __android_log_print(
                    ANDROID_LOG_INFO, "RawrLofic",
                    "LOFIC_LIVE_AE meter=%d mode=%d t=%lldus iso=%d shortHeadroomEv=%.2f clipped=%d cost=%.3fdB "
                    "(base50=%.3fdB) vfTargetLogE=%.2f normalNs=%lld floorNs=%lld scaleEv=%.2f",
                    context.config.metering, int(lcfg.mode), (long long)(lsol.shutterNs / 1000), lsol.iso,
                    double(lsol.shortHeadroomEv), lsol.shortWasClipped ? 1 : 0, double(lsol.bestCostDb),
                    double(lsol.baseIsoCostDb), step->targetLogExposure, (long long)normalNs,
                    (long long)lae::shutterFloorNs(lcfg), double(scaleEv));
            }
            return;
        }
        int32_t iso = step->request.iso;
        if (loficPhoto && !live && settings.mode != ae::Mode::IsoPriority && metadata.aeMode == 0 &&
            context.isoMin == lae::kIsoBase && context.isoAnalogMax >= lae::PreviewIso::kFirstUpperIso) {
            iso = loficPreviewIso_.resolve(iso, metadata.requestedSensitivity.value_or(0), metadata.sensitivity,
                                           reportedPerRequest);
#ifndef NDEBUG
            if ((loficAeLogCounter_++ % 12u) == 0u)
                __android_log_print(ANDROID_LOG_INFO, "RawrLofic",
                                    "LOFIC_PREVIEW_AE meter=%d t=%lld req=%d got=%d ratio=%.3f wanted=%d send=%d",
                                    context.config.metering, (long long)step->request.shutterNs,
                                    metadata.requestedSensitivity.value_or(0), metadata.sensitivity, reportedPerRequest,
                                    step->request.iso, iso);
#endif
        } else {
            loficPreviewIso_.reset();
        }
        controller->setRawrAeRequest(step->request.shutterNs, iso);
    }
}

// Rawr 17U fork: eased, so the shadows do not jump as the light changes; 0 at once when the look stops applying.
void SessionFrameCallbacks::setSceneTone(float shadows, float rangeCut, float highlightsCut, float blacksEv,
                                         std::uint64_t timestampNs) {
    if (!(shadows > 0.0f) || sceneToneNs_ == 0) {
        sceneShadows_ = std::max(0.0f, shadows);
        sceneRangeCut_ = shadows > 0.0f ? std::max(0.0f, rangeCut) : 0.0f;
        sceneHighlightsCut_ = shadows > 0.0f ? std::max(0.0f, highlightsCut) : 0.0f;
        sceneBlacks_ = shadows > 0.0f ? std::max(0.0f, blacksEv) : 0.0f;
    } else if (timestampNs > sceneToneNs_) {
        const double dt = std::min(double(timestampNs - sceneToneNs_) * 1e-9, 0.2);
        const float a = float(1.0 - std::exp(-dt / double(k17uShadowsTauSec)));
        sceneShadows_ += (shadows - sceneShadows_) * a;
        sceneRangeCut_ += (std::max(0.0f, rangeCut) - sceneRangeCut_) * a;
        sceneHighlightsCut_ += (std::max(0.0f, highlightsCut) - sceneHighlightsCut_) * a;
        sceneBlacks_ += (std::max(0.0f, blacksEv) - sceneBlacks_) * a;
    }
    sceneToneNs_ = timestampNs;
    develop::rendered::videoHighlightsCut.store(0.0f, std::memory_order_relaxed);
    engine_->look_.setSceneTone(sceneShadows_, sceneRangeCut_, sceneHighlightsCut_, sceneBlacks_);
}

void SessionFrameCallbacks::setVideoSceneTone(float highlightsCut, std::uint64_t timestampNs) {
    sceneShadows_ = sceneRangeCut_ = sceneBlacks_ = 0.0f;
    if (sceneToneNs_ == 0) {
        sceneHighlightsCut_ = highlightsCut;
    } else if (timestampNs > sceneToneNs_) {
        const double dt = std::min(double(timestampNs - sceneToneNs_) * 1e-9, 0.2);
        sceneHighlightsCut_ += (highlightsCut - sceneHighlightsCut_) *
                               float(1.0 - std::exp(-dt / double(rawrcam::color::luma17u::k17uVideoTauSec)));
    }
    if (highlightsCut <= 0.0f && sceneHighlightsCut_ < 0.5f) sceneHighlightsCut_ = 0.0f;  // the filter rests again
    sceneToneNs_ = timestampNs;
    develop::rendered::videoHighlightsCut.store(sceneHighlightsCut_, std::memory_order_relaxed);
    engine_->look_.setSceneTone(0.0f, 0.0f, sceneHighlightsCut_, 0.0f);
}

SessionFrameCallbacks::Daylight17u SessionFrameCallbacks::daylight17u() const {
    std::lock_guard<std::mutex> lock(rawrAeMutex_);
    const auto step = rawrAe_->last();
    return {step ? step->metered.brightLiftEv + step->metered.guardRecoverEv + step->metered.brightOverEv +
                             step->metered.dimLiftEv : 0.0f, sceneShadows_, sceneRangeCut_,
            sceneHighlightsCut_, sceneBlacks_, dayBlueShown_};
}

void SessionFrameCallbacks::setDayBlue(float weight, bool ease, double dtSec) {
    constexpr double kTauSec = 0.6;
    dayBlue_ = ease ? dayBlue_ + (weight - dayBlue_) * float(1.0 - std::exp(-std::clamp(dtSec, 0.0, 1.0) / kTauSec)) : weight;
    const float shown = ease ? rawrcam::color::rawr_ae::dayBlueStep(dayBlueShown_, dayBlue_) : weight;
    if (shown == dayBlueShown_) return;
    dayBlueShown_ = shown;
    engine_->look_.setSceneBlue(shown);
}

float SessionFrameCallbacks::postGainFor(const rawrcam::metadata::FrameMetadataSnapshot& metadata) {
    // rawr AE: the frame is shown at the smoothed target, whatever exposure
    // the sensor actually delivered (latency, integer ISO, flicker steps,
    // digital gain past the analog maximum). Camera2's post-RAW boost is not
    // used: AE OFF frames carry none, and the target already includes it.
    // A tagged one-shot still at the repeating exposure gets the same gain
    // (photo = viewfinder, digital gain included); bracket frames keep their
    // own exposure for the merge.
    if (rawrAeEngaged()) {
        const auto* controller = engine_->cameraControls_.controller();
        const auto context = controller->rawrAeContext();
        const auto exposure = rawrFrameExposure(metadata, context.reportedPerRequest);
        const bool tagged = metadata.optimizedStillRequestId && *metadata.optimizedStillRequestId != 0;
        std::lock_guard<std::mutex> lock(rawrAeMutex_);
        // Rawr 17U fork (Dec 15): a lens switch's first frames reached here before updateRawrAe started the AE over
        // for the new lens, and took the old lens's target: each lens needs its own exposure for the same picture
        // (1x f/1.67 vs 0.6x / tele), so 1x -> 0.6x showed ~1.3 EV dark and back one over-bright frame. Start over here.
        // Only a repeating frame does: a still delivered late from the lens before (generations are not in order:
        // going back to a parked lens returns to its older one) must not reset the AE running now; it skips the
        // residual instead.
        bool otherLens = false;
        if (const std::uint64_t generation =
                metadata.cameraContext ? metadata.cameraContext->cameraContextGeneration : 0;
            generation != 0 && generation != rawrAeCameraGeneration_) {
            // Nor does a frame from a lens that is not the one in use (an untagged ZSL reference finishing late).
            if (tagged || (context.generation != 0 && generation != context.generation)) {
                otherLens = true;
            } else {
                (void)selectRawrAeLocked(generation);
            }
        }
        // The request in effect when the frame was taken: a burst is asked for its gain only once it
        // is in (seconds later for 200 MP frames), by which time the viewfinder may have moved on.
        const auto& last = rawrAe_->last();
        const auto requested = rawrAe_->requestLogExposureAt(metadata.timestampNs);
        const double requestedLog = requested.value_or(
            last ? std::log2(double(last->request.shutterNs) * double(last->request.iso)) : 0.0);
        // Rawr 17U fork: a 1x 50MP Q still shortened for its stronger signal counts as the exposure it was metered at.
        const double frameLog =
            !exposure ? 0.0
            : tagged && (requested || last)
                ? rawrcam::camera::fullSizeMatchedLogExposure(
                      exposure->logExposure(), requestedLog,
                      metadata.cameraContext && metadata.cameraContext->photoPlacement)
                : exposure->logExposure();
        const bool atRepeating =
            !tagged || (exposure && (requested || last) && std::abs(frameLog - requestedLog) <
                            rawrcam::camera::fullSizeMatchTolerance(
                                metadata.cameraContext && metadata.cameraContext->photoPlacement));
        if (exposure && atRepeating && !otherLens) {
            // Extra attenuation is local to the paired LOFIC preview across all 4 metering modes.
            // Ordinary lenses, recording and tagged stills retain the upstream gain limits.
            if (!tagged && loficAe_.primed() && !context.video && !context.spotActive &&
                rawrcam::imaging::LoficGrab::instance().active()) {
                const auto target = rawrAe_->targetAt(metadata.timestampNs);
                const std::optional<double> effectiveTarget =
                    target ? target : (last ? std::optional<double>(last->targetLogExposure) : std::nullopt);
                if (effectiveTarget) {
                    const float ev = std::clamp(float(*effectiveTarget - exposure->logExposure()), -7.0f, 4.0f);
                    return std::min(std::exp2(ev), tonemap::kMaxAePostGain);
                }
            }
            if (const auto residual = rawrAe_->residualEvFor(
                    metadata.timestampNs,
                    tagged ? rawrcam::camera::fullSizeShownLogExposure(
                                 frameLog, exposure->logExposure(), exposure->shutterNs, exposure->iso,
                                 metadata.cameraContext && metadata.cameraContext->photoPlacement)
                           : frameLog)) {
                if (!tagged) {
                    lastShownResidualEv_ = *residual;
                    lastShownResidualNs_ = metadata.timestampNs;
                }
                return std::clamp(std::exp2(*residual), 1.0f / 16.0f, tonemap::kMaxAePostGain);
            }
            // A new lens's first frames, before its AE has metered one, at the exposure Rawr AE gave it (AE off):
            // shown with the lift the last lens had (the highlight headroom Rawr AE keeps), not without any.
            // Audit 9: only the lift of a frame just before (a switch), not one from before a pause or a restart.
            if (!tagged && metadata.aeMode == 0 && lastShownResidualEv_ &&
                metadata.timestampNs >= lastShownResidualNs_ && metadata.timestampNs - lastShownResidualNs_ < 1'500'000'000ULL)
                return std::clamp(std::exp2(*lastShownResidualEv_), 1.0f / 16.0f, tonemap::kMaxAePostGain);
        }
    }
    // Camera2 boost (100 == 1x) shaped by the user cap + HighlightProtection
    // knee width. Both live on SessionEngine so preview/stills share one
    // choke point.
    // HDR+ Bracketed headroom is lifted back here as a linear gain, so the
    // viewfinder, AutoKey and frozen still gains all see the scene at Camera2
    // AE brightness. Highlights above display white are the render's: AgX,
    // NTRL (DaVinci Intermediate), film and log LUT inputs roll them off;
    // only direct sRGB/Rec.709 clip, as for any capture.
    const float gain = rawrcam::color::effectiveAePostGain(metadata.postRawSensitivityBoost, engine_->maxAePostGain(),
                                                           engine_->postGainKneeWidthEv());
    // M with a shutter past the viewfinder cap: the viewfinder runs the cap at
    // raised ISO; where ISO ran out, show the rest as gain (capture = preview).
    if (const auto* controller = engine_->cameraControls_.controller();
        controller && metadata.aeMode == 0 && !(metadata.optimizedStillRequestId && *metadata.optimizedStillRequestId != 0)) {
        const auto context = controller->rawrAeContext();
        const auto exposure = rawrFrameExposure(metadata, context.reportedPerRequest);
        if (context.manualActive && exposure && context.manualExposureNs > 0 && context.manualIso > 0) {
            const double deficit = double(context.manualExposureNs) * double(context.manualIso) /
                                   (exposure->shutterNs * exposure->iso);
            if (deficit > 1.01) return std::clamp(gain * float(deficit), 1.0f / 16.0f, tonemap::kMaxAePostGain);
        }
    }
    // HDR+ Bracketed with Camera2 AE: lift by reference / actual exposure so
    // compensation steps and AE re-convergence never show (ExposureNormalizer).
    constexpr int32_t kAeModeOff = 0, kAeStateConverged = 2, kAeStateLocked = 3, kAeStateFlashRequired = 4;
    const bool tagged = metadata.optimizedStillRequestId && *metadata.optimizedStillRequestId != 0;
    if (engine_->hdrHeadroomMaxEv() < 0.0f && metadata.aeMode != kAeModeOff && !tagged) {
        const double exposure = rawrcam::capture::multiframe::linearExposure(metadata);
        if (exposure > 0.0) {
            const bool settled = metadata.aeState == kAeStateConverged || metadata.aeState == kAeStateLocked ||
                                 metadata.aeState == kAeStateFlashRequired;
            float lift;
            {
                std::lock_guard<std::mutex> lock(normalizerMutex_);
                lift = normalizer_.update(metadata.timestampNs, exposure, engine_->reportedHeadroomEvFor(metadata),
                                          settled);
            }
            return std::clamp(gain * std::exp2(lift), 1.0f / 16.0f, tonemap::kMaxAePostGain);
        }
    } else if (!tagged) {
        std::lock_guard<std::mutex> lock(normalizerMutex_);
        if (normalizer_.primed()) normalizer_.reset();
    }
    const float headroomEv = engine_->reportedHeadroomEvFor(metadata);
    float lifted = headroomEv < 0.0f ? std::min(tonemap::kMaxAePostGain, gain * std::exp2(-headroomEv)) : gain;
    // Rawr 17U fork: the adaptive LOFIC exposure brightens the Long; the viewfinder takes it back so it keeps the
    // look AE chose (the LOFIC photo is rendered from its own meter).
    if (const auto* controller = engine_->cameraControls_.controller()) {
        const float loficEv = controller->loficBiasEvFor(metadata.aeMode, metadata.aeCompensationSteps);
        if (loficEv > 0.0f) lifted = std::max(1.0f / 16.0f, lifted * std::exp2(-loficEv));
    }
    return lifted;
}

std::optional<float> SessionFrameCallbacks::normalizedLiftEv(std::uint64_t timestampNs) const {
    std::lock_guard<std::mutex> lock(normalizerMutex_);
    return normalizer_.liftFor(timestampNs);
}

void SessionFrameCallbacks::applyAutoKey(tonemap::TonemapParams& tone,
                                         const rawrcam::metadata::FrameMetadataSnapshot& metadata) {
    // The noise limit assumes the next photo's merge, so the viewfinder shows
    // the lift the photo will get.
    const auto noise = SessionEngine::liftNoiseFor(metadata, tone.aePostGain * std::exp2(tone.exposureEV),
                                                   engine_->expectedMergeFrames());
    engine_->noteLiftNoise(noise);
    engine_->applyAutoKey(tone, noise);
}

std::array<float, 4> SessionFrameCallbacks::sceneMeteringSpot() {
    const auto* controller = engine_->cameraControls_.controller();
    if (!controller) return {};
    const auto context = controller->rawrAeContext();
    if (!context.engaged || !context.spotActive) return {};
    // The Camera2 spot region's footprint: 1/8 of each dimension.
    constexpr float kHalf = 1.0f / 16.0f;
    const float cx = std::clamp(context.spotX, kHalf, 1.0f - kHalf);
    const float cy = std::clamp(context.spotY, kHalf, 1.0f - kHalf);
    return {cx - kHalf, cy - kHalf, cx + kHalf, cy + kHalf};
}

uint32_t SessionFrameCallbacks::sceneMeteringWeighting() {
    const auto* controller = engine_->cameraControls_.controller();
    if (!controller) return 0;
    const auto context = controller->rawrAeContext();
    if (!context.engaged) return 0;
    // Highlight-weighted keeps matrix weighting; it changes the policy only.
    const int m = context.config.metering;
    return m == 1 || m == 2 ? uint32_t(m) : 0u;
}

std::array<float, 4> SessionFrameCallbacks::sceneMeteringFocus() {
    const auto* controller = engine_->cameraControls_.controller();
    if (!controller) return {};
    const auto context = controller->rawrAeContext();
    // Matrix only: a spot meters the tapped area itself, the averages and
    // highlight-weighted keep their whole-frame meaning.
    if (!context.engaged || context.spotActive || context.config.metering != 0 || !context.focusArea) return {};
    // The AF region is in active-array coordinates; a 60 fps mode holds the sensor centre in part of the frame
    // (SessionEngine::frameFromActiveShiftLocked, as the tap was mapped): back onto the frame.
    const float sx = engine_->frameShiftX_.load(std::memory_order_relaxed);
    const float sy = engine_->frameShiftY_.load(std::memory_order_relaxed);
    auto area = *context.focusArea;
    area[0] = std::clamp(area[0] + sx, 0.0f, 1.0f);
    area[1] = std::clamp(area[1] + sy, 0.0f, 1.0f);
    area[2] = std::clamp(area[2] + sx, 0.0f, 1.0f);
    area[3] = std::clamp(area[3] + sy, 0.0f, 1.0f);
    if (!(area[2] > area[0] && area[3] > area[1])) return {};  // off the frame entirely
    return area;
}

namespace {
// WB sampler trace: logcat (tag RawrWbPick) and the session diagnostics.
void wbPickLog(SessionEngine* engine, const std::string& line) {
    __android_log_print(ANDROID_LOG_INFO, "RawrWbPick", "%s", line.c_str());
    engine->recordDiagnosticLine(line);
}
}  // namespace

std::array<float, 4> SessionFrameCallbacks::sceneWbSample() {
    std::lock_guard<std::mutex> lock(engine_->wbPickMutex_);
    if (!engine_->wbPickPending_) return {};
    // About 5% of each dimension around the tapped point.
    constexpr float kHalf = 0.025f;
    const float cx = std::clamp(engine_->wbPickX_, kHalf, 1.0f - kHalf);
    const float cy = std::clamp(engine_->wbPickY_, kHalf, 1.0f - kHalf);
    return {cx - kHalf, cy - kHalf, cx + kHalf, cy + kHalf};
}

void SessionFrameCallbacks::updateWbPick(const image_scopes::SceneExposureStatsData* stats) {
    float ratioR = 0.0f, ratioB = 0.0f;
    {
        std::lock_guard<std::mutex> lock(engine_->wbPickMutex_);
        if (!engine_->wbPickPending_) return;
        // The sums are camera RGB after the frame's WB gains (the scopes
        // processor balances a recording's picture): equal channels are neutral
        // in the render. Needs enough unclipped
        // samples with signal; otherwise try the next frames, then give up.
        constexpr uint32_t kMinSamples = 16;
        const bool usable = stats && stats->wbSampleCount >= kMinSamples && stats->wbSampleSum[1] > 0u;
        if (!usable) {
            if (--engine_->wbPickFramesLeft_ <= 0) {
                engine_->wbPickPending_ = false;
                wbPickLog(engine_, "WB_PICK failed: no usable samples (too dark or clipped)");
            }
            return;
        }
        const double r = double(stats->wbSampleSum[0]), g = double(stats->wbSampleSum[1]), b = double(stats->wbSampleSum[2]);
        const double meanG = g / double(stats->wbSampleCount) / double(image_scopes::kSceneSampleScale);
        if (!(r > 0.0) || !(b > 0.0) || meanG < 1.0e-3) {
            if (--engine_->wbPickFramesLeft_ <= 0) {
                engine_->wbPickPending_ = false;
                wbPickLog(engine_, "WB_PICK failed: area too dark");
            }
            return;
        }
        ratioR = float(g / r);
        ratioB = float(g / b);
        engine_->wbPickPending_ = false;
        wbPickLog(engine_, "WB_PICK samples=" + std::to_string(stats->wbSampleCount) + " meanRGB/G=" +
                      std::to_string(r / g) + "," + std::to_string(b / g));
    }
    if (auto* controller = engine_->cameraControls_.controller()) controller->pickWhiteBalance(ratioR, ratioB);
}

bool SessionFrameCallbacks::sceneKeyMeteringEnabled() {
    {
        std::lock_guard<std::mutex> lock(engine_->wbPickMutex_);
        if (engine_->wbPickPending_) return true;
    }
    return nightProbeActive_.load(std::memory_order_relaxed) || engine_->hdrHeadroomMaxEv() < 0.0f || rawrAeEngaged() || (engine_->autoKeyMode() != rawrcam::color::AutoKeyMode::Off &&
                                                   !engine_->sceneReferredRender_.load(std::memory_order_relaxed));
}

std::optional<float> SessionFrameCallbacks::rawrHeadroomEv() const {
    if (!rawrAeEngaged()) return std::nullopt;
    std::lock_guard<std::mutex> lock(rawrAeMutex_);
    const auto& last = rawrAe_->last();
    if (!last) return std::nullopt;
    return -std::max(0.0f, last->headroomEv);
}

void SessionFrameCallbacks::updateHdrHeadroom(const image_scopes::SceneExposureStatsData* stats, float clipLuma,
                                              const rawrcam::metadata::FrameMetadataSnapshot& metadata,
                                              std::uint64_t timestampNs) {
    auto* controller = engine_->cameraControls_.controller();
    const float floorEv = engine_->hdrHeadroomMaxEv();
    if (!controller) return;
    if (!(floorEv < 0.0f)) {
        headroomMeter_.reset();
        return;
    }
    // Manual exposure keeps the user's shutter/ISO; one-shot frames and AE
    // transitions say nothing about the repeating exposure.
    constexpr int32_t kAeModeOff = 0, kAeStateSearching = 1;
    if (!stats || !(clipLuma > 0.0f) || metadata.aeMode == kAeModeOff || metadata.aeState == kAeStateSearching ||
        !metadata.aeCompensationSteps || (metadata.optimizedStillRequestId && *metadata.optimizedStillRequestId != 0))
        return;
    // Low light: once Camera2 AE is adding gain, every EV of headroom is an
    // EV of shadow noise; lights at night are not worth it. Judge the light
    // by the exposure Camera2 AE would use without headroom (this frame's
    // shutter is already shortened by it), and ease the floor from the full
    // underexposure up to kLowLightFloorEv over two stops, so a scene near
    // the threshold does not flip between limits.
    constexpr double kLowLightBegin = 20e6 * 1600.0;  // 1/50 s at ISO 1600, in ns x ISO
    constexpr float kLowLightFloorEv = -1.5f;
    const float appliedEv = engine_->hdrHeadroomEvFor(metadata);
    float meterFloorEv = floorEv;
    if (metadata.exposureTimeNs > 0 && metadata.sensitivity > 0 && floorEv < kLowLightFloorEv) {
        const double normal = double(metadata.exposureTimeNs) * double(metadata.sensitivity) *
                              std::exp2(-double(appliedEv));
        const float t = std::clamp(float(std::log2(normal / kLowLightBegin)) * 0.5f, 0.0f, 1.0f);
        meterFloorEv = floorEv + (kLowLightFloorEv - floorEv) * t;
    }
    const auto target =
        headroomMeter_.update(stats->weightedBins, stats->totalWeight, std::log2(clipLuma), appliedEv,
                              meterFloorEv, timestampNs);
    if (target) controller->setHdrHeadroomEv(*target);
}

std::optional<rawrcam::pipeline::FrameDiagnosticsPort::SceneKeyFeedback> SessionFrameCallbacks::updateSceneKey(
    std::uint32_t slotIndex, const rawrcam::metadata::FrameMetadataSnapshot& metadata, std::uint64_t timestampNs,
    bool recording) {
    static_assert(image_scopes::kSceneExposureBins == rawrcam::color::kSceneKeyBins);
    static_assert(image_scopes::kSceneExposureMinEv == rawrcam::color::kSceneKeyMinEv);
    static_assert(image_scopes::kSceneExposureMaxEv == rawrcam::color::kSceneKeyMaxEv);
    const auto stats = engine_->monitoringCoordinator_.scopes().consumeSceneExposure(slotIndex);
    const float clipLuma = engine_->monitoringCoordinator_.scopes().sceneClipLuma(slotIndex);
    const float meterScale = engine_->monitoringCoordinator_.scopes().sceneMeterScale(slotIndex);
    updateWbPick(stats ? &*stats : nullptr);
    updateRawrAe(stats ? &*stats : nullptr, clipLuma, meterScale, metadata, timestampNs);
    updateHdrHeadroom(stats ? &*stats : nullptr, clipLuma, metadata, timestampNs);
    const auto mode = engine_->autoKeyMode();
    if (mode == rawrcam::color::AutoKeyMode::Off || !sceneKeyMeteringEnabled()) {
        autoKeySmoother_.reset();
        keySmoother_.reset();
        highlightSmoother_.reset();
        std::lock_guard<std::mutex> lock(engine_->autoKeyMutex_);
        engine_->autoKeyCurve_ = {};
        return std::nullopt;
    }
    // One-shot bracket/probe exposures must not move the repeating-scene curve.
    if (!stats || (metadata.optimizedStillRequestId && *metadata.optimizedStillRequestId != 0)) return std::nullopt;
    const float scaleEv = meterScale > 1.0f ? std::log2(meterScale) : 0.0f;
    const auto keyEv = rawrcam::color::sceneKeyEv(stats->weightedBins);
    if (!keyEv) return std::nullopt;
    // Includes the HDR+ headroom lift, like the render gain it predicts.
    const float halGain = postGainFor(metadata);
    const auto highEv = rawrcam::color::scenePercentileEv(stats->weightedBins, 0.95f);
    if (!highEv) return std::nullopt;
    auto curve =
        rawrcam::color::autoKeyCurve(*keyEv + scaleEv, *highEv + scaleEv, halGain, rawrcam::color::autoKeyPolicy(mode));
    // rawr AE placed a dim scene deliberately low (night look): AutoKey's
    // lift gives that offset back first, so it never lifts the night away.
    {
        std::lock_guard<std::mutex> lock(rawrAeMutex_);
        if (rawrAe_->primed() && rawrAe_->last())
            curve.liftEv = std::max(0.0f, curve.liftEv + rawrAe_->last()->metered.nightOffsetEv);
    }
    // Recording eases the tone curve over 1 s (upstream); responsive video AE keeps the 0.3 s viewfinder pace, so
    // the curve settles with the exposure instead of drifting on for seconds after it.
    const bool slowTone = recording && !rawrcam::geometry::stabilizerTuning().videoAeResponsive;
    curve.liftEv = autoKeySmoother_.update(curve.liftEv, timestampNs, slowTone);
    curve.keyEv = keySmoother_.update(curve.keyEv, timestampNs, slowTone);
    curve.highlightEv = highlightSmoother_.update(curve.highlightEv, timestampNs, slowTone);
    curve.liftEv = std::min(curve.liftEv, tonemap::adaptiveToneMaxLift(curve));
    {
        std::lock_guard<std::mutex> lock(engine_->autoKeyMutex_);
        engine_->autoKeyCurve_ = curve;
    }
    return SceneKeyFeedback{*keyEv + scaleEv, curve.liftEv};
}

void SessionFrameCallbacks::advanceStill() { engine_->capture_.single().advance(); }
bool SessionFrameCallbacks::isStillCaptureRequested() { return engine_->capture_.single().captureRequested(); }
bool SessionFrameCallbacks::isFullSizeStillCopy(const rawrcam::metadata::FrameMetadataSnapshot& metadata) {
    return engine_->isFullSizeStillCopy(metadata);
}
void SessionFrameCallbacks::observeFullSizeStillCopy(const rawrcam::metadata::FrameMetadataSnapshot& metadata,
                                                     const rawrcam::color::FrameColorTransform& color) {
    engine_->observeFullSizeBurstFrame(metadata, color);
}
bool SessionFrameCallbacks::fullSizeStillPending() { return engine_->fullSizeStillPending(); }
bool SessionFrameCallbacks::deferSubmittedFrame(const rawrcam::metadata::FrameMetadataSnapshot& metadata,
                                                const rawrcam::color::FrameColorTransform& colorState,
                                                const tonemap::TonemapParams& tonemapParams, float aePostGain,
                                                bool filmEnabled, const spektrafilm_native::FilmLook& filmLook) {
    // The processing worker may still hold frames that arrived before the
    // shutter was accepted. Do not let queue delay turn one into the photo.
    if (!engine_->capture_.acceptsStillTimestamp(metadata.timestampNs)) return false;
    auto tone = tonemapParams;
    engine_->applyAutoKey(tone, SessionEngine::liftNoiseFor(metadata, aePostGain * std::exp2(tone.exposureEV), 1u));
    // A full-size still's binned copy: the photo is the full-size frame.
    if (auto fullSize = engine_->claimFullSizeStill(metadata)) {
        auto full = metadata;
        full.cameraContext = std::move(fullSize);
        return engine_->capture_.single().deferSubmittedFrame(full, colorState, tone, aePostGain, filmEnabled,
                                                              filmLook);
    }
    if (engine_->fullSizeStillsOnly()) return false;
    return engine_->capture_.single().deferSubmittedFrame(metadata, colorState, tone, aePostGain, filmEnabled,
                                                          filmLook);
}
bool SessionFrameCallbacks::beginDeferredSnapshot(AImage* imageLease, AHardwareBuffer* ahb, std::uint64_t timestampNs,
                                                  int acquireFenceFd) {
    if (engine_->fullSizeStillClaimed(timestampNs)) return engine_->snapshotFullSizeStill(imageLease, timestampNs);
    return engine_->capture_.single().beginDeferredSnapshot(imageLease, ahb, timestampNs, acquireFenceFd);
}

void SessionFrameCallbacks::discardScopesSlot(std::uint32_t slotIndex) {
    engine_->monitoringCoordinator_.scopes().discardFrameSlot(slotIndex);
}
void SessionFrameCallbacks::retireScopesSlot(std::uint32_t slotIndex) {
    engine_->monitoringCoordinator_.scopes().retireFrameSlot(slotIndex);
}
std::optional<rawrcam::pipeline::FrameDiagnosticsPort::RenderedFeedback> SessionFrameCallbacks::consumeExposureFeedback(
    std::uint32_t slotIndex) {
    const auto feedback = engine_->monitoringCoordinator_.scopes().consumeExposureFeedback(slotIndex);
    if (!feedback) return std::nullopt;
    RenderedFeedback out;
    out.lumaP50 = feedback->lumaP50;
    out.lumaP95 = feedback->lumaP95;
    out.lumaP99 = feedback->lumaP99;
    out.brightFraction90 = feedback->brightFraction90;
    out.brightFraction96 = feedback->brightFraction96;
    out.anyChannelClippedFraction = feedback->anyChannelClippedFraction;
    return out;
}
bool SessionFrameCallbacks::overlayNeedsRawState() { return engine_->monitoringCoordinator_.overlay().needsRawState(); }
void SessionFrameCallbacks::recordAuditFrame(const rawrcam::metadata::FrameMetadataSnapshot& metadata,
                                             const rawrcam::color::FrameColorTransform& colorState) {
    if (engine_->frameAuditWriter_) {
        engine_->frameAuditWriter_->recordCompletedFrame(metadata, colorState);
    }
}
void SessionFrameCallbacks::integrityComplete(std::uint32_t slotIndex) {
    engine_->rawIntegrityProbe_.complete(slotIndex);
}

bool SessionFrameCallbacks::cpuCopyNeedsSample() { return engine_->rawCpuCopyProbe_.needsSample(); }
rawrcam::pipeline::FrameDiagnosticsPort::CpuCopyOutcome SessionFrameCallbacks::sampleCpuCopy(
    AImage* image, AHardwareBuffer* ahb, int acquireFenceFd, std::uint64_t timestampNs) {
    int fenceFd = acquireFenceFd;
    const bool copied = engine_->rawCpuCopyProbe_.sample(image, ahb, acquireFenceFd, timestampNs, &fenceFd);
    return CpuCopyOutcome{fenceFd == -2, copied, fenceFd};
}

void SessionFrameCallbacks::configureMultiframe(uint32_t width, uint32_t height, uint32_t cfa) {
    engine_->capture_.multiframe().configure(width, height, cfa);
}
void SessionFrameCallbacks::resetMultiframe() noexcept { engine_->capture_.multiframe().reset(); }
void SessionFrameCallbacks::shutdownMultiframe() noexcept { engine_->capture_.multiframe().shutdown(); }
bool SessionFrameCallbacks::multiframeEnabled() const noexcept {
    return engine_->capture_.multiframe().experimentalMultiframeEnabled();
}
void SessionFrameCallbacks::recordMultiframeFrame(VkCommandBuffer command, VkImage rawCopy, uint64_t timestampNs,
                                                  const metadata::FrameMetadataSnapshot& metadata,
                                                  const color::FrameColorTransform& color) {
    engine_->capture_.multiframe().recordFrame(command, rawCopy, timestampNs, metadata, color);
}
void SessionFrameCallbacks::recordMultiframeFrameFromBuffer(VkCommandBuffer command, VkBuffer rawBuffer,
                                                            uint32_t rowLengthPixels, uint64_t timestampNs,
                                                            const metadata::FrameMetadataSnapshot& metadata,
                                                            const color::FrameColorTransform& color) {
    engine_->capture_.multiframe().recordFrameFromBuffer(command, rawBuffer, rowLengthPixels, timestampNs, metadata,
                                                         color);
}
void SessionFrameCallbacks::retireMultiframeFrame(uint64_t timestampNs) noexcept {
    engine_->capture_.multiframe().retireFrame(timestampNs);
}

bool SessionFrameCallbacks::detachedCaptureActive() const noexcept { return engine_->hqStillDetachedWorkActive(); }
void SessionFrameCallbacks::resetStillProcessing() noexcept { engine_->capture_.single().resetHqProcessing(); }
void SessionFrameCallbacks::configureStillSnapshot(uint32_t width, uint32_t height, uint64_t generation) {
    engine_->capture_.single().configureRawSnapshot(width, height, generation);
}
void SessionFrameCallbacks::commitMultiframeFrame(uint64_t timestampNs) noexcept {
    engine_->capture_.multiframe().commitFrame(timestampNs);
}
void SessionFrameCallbacks::discardMultiframeFrame(uint64_t timestampNs) noexcept {
    engine_->capture_.multiframe().discardFrame(timestampNs);
}
}  // namespace rawrcam::session
