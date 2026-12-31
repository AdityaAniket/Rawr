#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

#include "camera/FreshLensWait.h"
#include "capture/CaptureRequest.h"
#include "capture/BurstLimits.h"
#include "capture/multiframe/BracketExposure.h"
#include "capture/multiframe/QuickPhotos.h"
#include "capture/single/AutoTrigger.h"
#include "capture/persistence/CaptureJob.h"
#include "develop/render/DenoiseProfile.h"
#include "local_tone/ExposureFusion.h"
// Still + multiframe capture routing.
#include "camera/NativeCameraController.h"
#include "diagnostics/logging/NativeLog.h"
#include "session/SessionEngine.h"

namespace rawrcam::session {
uint64_t SessionEngine::recoverStill(const std::string& name, bool multiframe, int dng, int merged, int jpeg) {
    std::lock_guard<std::mutex> lock(mu_);
    try {
        // recover() owns the descriptors from its first statement, including when it throws.
        if (vulkanContext_.device() != VK_NULL_HANDLE && (dng >= 0 || merged >= 0 || jpeg >= 0))
            return capture_.single().recover(name, multiframe, dng, merged, jpeg);
    } catch (const std::exception& e) {
        appendDiagnostic("STILL_RECOVERY_FAILED " + std::string(e.what()));
        return 0;
    }
    for (int fd : {dng, merged, jpeg})
        if (fd >= 0) close(fd);
    return 0;
}

namespace {
constexpr uint64_t kFullSizeUltraPixels = 100'000'000;  // 200 MP stills
}  // namespace

uint64_t SessionEngine::requestRawStillCapture(rawrcam::encoding::dng::DngCaptureContext dngContext,
                                               rawrcam::capture::JpegCaptureRequest jpegContext) {
    // Rejections close the destinations as the contexts go out of scope.
    if (!dngContext.outputFd.valid() && !jpegContext.output.outputFd.valid()) {
        appendDiagnostic("RAW_STILL_CAPTURE_REQUEST_REJECTED reason=invalid_dng_fd");
        return 0;
    }
    const auto pressedNote = exposureNoteNow();  // before any wait below, as prepareExperimentalMultiframe
    const auto pressedDaylight = pipelineCallbacks_.daylight17u();
    const bool jpegRequested = jpegContext.output.outputFd.valid();
    if (jpegRequested && (jpegContext.output.quality < 95 || jpegContext.output.quality > 100)) {
        appendDiagnostic("RAW_STILL_CAPTURE_REQUEST_REJECTED reason=invalid_jpeg_quality quality=" +
                         std::to_string(jpegContext.output.quality));
        return 0;
    }
    auto* camera = cameraControls_.controller();
    if (!camera || !camera->stillCaptureMetadataReady()) {
        appendDiagnostic("RAW_STILL_CAPTURE_REQUEST_REJECTED reason=camera_not_streaming");
        return 0;
    }
    const bool fullSize = camera->hasFullSizeCapture();
    // Flash (from apos-fandango's rawr-xiaomi14u): its own fresh frame (precapture + still, or M's single flash); it covers a long M shutter too.
    const bool flash = !fullSize && camera->flashStillArmed();
    const auto longExposure = fullSize || flash ? std::nullopt : camera->deferredCaptureExposure();
    // A press while earlier stills still hold the capture budget (a 200 MP
    // frame is 382 MiB until saved) waits for it instead of being refused.
    // Presses run on the capture queue; the session lock isn't held.
    uint64_t snapshotBytes = 0;
    {
        std::lock_guard<std::mutex> lock(mu_);
        snapshotBytes = capture_.single().rawSnapshotBytes();
    }
    if (snapshotBytes && !rawrcam::capture::persistence::canReserve(filesDir_, snapshotBytes, true)) {
        const auto start = std::chrono::steady_clock::now();
        const auto deadline = start + std::chrono::seconds(5);
        bool admitted = false;
        while (!admitted && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            admitted = rawrcam::capture::persistence::canReserve(filesDir_, snapshotBytes, true);
        }
        appendDiagnostic("RAW_STILL_CAPTURE_BUDGET_WAIT admitted=" + std::to_string(admitted ? 1 : 0) + " waitedMs=" +
                         std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                                            std::chrono::steady_clock::now() - start)
                                            .count()));
    }
    std::unique_lock<std::mutex> lock(mu_);
    dngContext.autoKeyEv = appliedAutoKeyEv();
    // Rawr 17U fork: the photo's own look carries what the scene does to its Local tone, as the viewfinder shows them.
    if (jpegContext.develop.look) {
        tonemap_integration::addSceneTone(*jpegContext.develop.look, pressedDaylight.shadows, pressedDaylight.rangeCut,
                                              pressedDaylight.highlightsCut, pressedDaylight.blacksEv);
        tonemap_integration::addSceneBlue(*jpegContext.develop.look, pressedDaylight.blue);
    }
    if (dngContext.captureTone) {
        auto capturedTone = std::make_shared<tonemap::TonemapParams>(*dngContext.captureTone);
        // The frame is picked later; noise-limit by the latest viewfinder frame.
        applyAutoKey(*capturedTone, latestLiftNoise(capturedTone->aePostGain * std::exp2(capturedTone->exposureEV)));
        capturedTone->exposureNote = pressedNote;
        dngContext.captureTone = std::move(capturedTone);
    }
    // Long exposure: the viewfinder runs a shorter shutter, so the capture is
    // its own one-shot frame; wait for it instead of the next viewfinder frame.
    // Flash (from apos-fandango's rawr-xiaomi14u): precapture (up to 1.5 s) + the still; an M flash at a long shutter adds
    // its exposure.
    const auto flashWait = std::chrono::milliseconds(
        4500 + (flash ? camera->controlState().requestedExposureTimeNs / 1'000'000 : 0));
    // Armed before the request exists, so no viewfinder frame can slip in between (from apos-fandango's rawr-xiaomi14u
    // 565b087a: a long exposure took the first viewfinder frame after the press instead of its own).
    if (flash) capture_.single().expectOptimizedFrameForNextRequest(flashWait);
    if (longExposure)
        capture_.single().expectOptimizedFrameForNextRequest(
            std::chrono::milliseconds(longExposure->exposureTimeNs / 1'000'000 + 1000));
    const uint64_t requestId = capture_.requestSingle(std::move(dngContext), std::move(jpegContext), [this] {
        return ingressQueue_.latestTimestamp(realtime_.generation());
    });
    if (requestId != 0 && fullSize) {
        // Capture-stream lens: the photo is the full-size still this request asks for.
        // The sensor switch takes ~0.4 s at 50 MP; a 200 MP still takes ~1 s
        // on the telephoto and ~4.5 s on the main camera.
        auto wait = std::chrono::milliseconds(1500);
        {
            std::lock_guard<std::mutex> stillLock(fullSize_.mutex);
            fullSize_.requestIds.insert(requestId);
            if (fullSize_.context && uint64_t(fullSize_.context->geometry.rawBufferWidth) *
                                             fullSize_.context->geometry.rawBufferHeight >
                                         kFullSizeUltraPixels)
                wait = std::chrono::milliseconds(8000);
        }
        if (const auto exposure = camera->deferredCaptureExposure())
            wait += std::chrono::milliseconds(exposure->exposureTimeNs / 1'000'000);
        capture_.single().expectOptimizedFrame(requestId, wait);
        // Focus preparation consumes callback results; never wait under mu_.
        lock.unlock();
        const bool sent = camera->captureFullSize(requestId, 1);
        lock.lock();
        if (!sent) {
            capture_.single().failAcquisition(requestId, "full_size_preparation_failed");
            std::lock_guard<std::mutex> stillLock(fullSize_.mutex);
            fullSize_.requestIds.erase(requestId);
            appendDiagnostic("FULL_SIZE_SUBMIT_FAILED requestId=" + std::to_string(requestId));
        }
    }
    if (requestId != 0 && flash) {
        capture_.single().expectOptimizedFrame(requestId, flashWait);
        // The precapture wait reads callback results; never under mu_.
        lock.unlock();
        const bool sent = camera->captureFlash(requestId);
        lock.lock();
        if (!sent) {
            capture_.single().expectOptimizedFrame(requestId);
            appendDiagnostic("RAW_STILL_FLASH_SUBMIT_FAILED requestId=" + std::to_string(requestId));
        }
    }
    if (requestId != 0 && longExposure) {
        const auto waitMs = std::chrono::milliseconds(longExposure->exposureTimeNs / 1'000'000 + 1000);
        capture_.single().expectOptimizedFrame(requestId, waitMs);
        if (!camera->captureLongExposure(requestId, nullptr)) {
            // Nothing submitted: fall back to the viewfinder frame promptly.
            capture_.single().expectOptimizedFrame(requestId);
            appendDiagnostic("RAW_STILL_LONG_EXPOSURE_SUBMIT_FAILED requestId=" + std::to_string(requestId));
        }
    }
    finalizeDeferredSurfaceDetach();
    return requestId;
}

bool SessionEngine::stillCaptureHoldsCamera() {
    std::lock_guard<std::mutex> lock(mu_);
    return capture_.holdsCameraFrames();
}

std::string SessionEngine::pollDngWriteCompletion() {
    std::lock_guard<std::mutex> lock(mu_);
    return capture_.pollDng();
}

std::string SessionEngine::pollJpegWriteCompletion() {
    std::lock_guard<std::mutex> lock(mu_);
    const auto result = capture_.pollJpeg();
    finalizeDeferredSurfaceDetach();
    return result;
}

void SessionEngine::setPersistZslRingEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(mu_);
    capture_.multiframe().setPersistZslRingEnabled(enabled);
    LOGI("ZSL_RING enabled=%s", enabled ? "true" : "false");
}
void SessionEngine::setExperimentalMultiframeEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(mu_);
    multiframeWanted_ = enabled;
    if (enabled || !multiframePressInFlight_) applyMultiframeSwitchLocked();
}
void SessionEngine::applyMultiframeSwitchLocked() {
    if (capture_.multiframe().experimentalMultiframeEnabled() == multiframeWanted_) return;
    if (!multiframeWanted_) {
        // Rawr 17U fork: HDR+ Bracketed's dark frames come through the ring after the press: it stays until they are in
        // (looked at again on every frame, SessionEngine::processIngress).
        const auto hold = capture_.multiframe().bracketHold();
        if (hold.opened != hold.done) return;
        // ... and the viewfinder's frames on the GPU may still be written into it.
        if (vulkanContext_.device()) {
            std::lock_guard<std::mutex> queueLock(queueSubmitMutex_);
            (void)vkQueueWaitIdle(vulkanContext_.queue());
        }
    }
    capture_.multiframe().setExperimentalMultiframeEnabled(multiframeWanted_);
    // Fill the bridge the ring copies from, so the toggle needs no camera
    // restart. Turning off keeps it until the next reconfigure drops it.
    if (multiframeWanted_) realtime_.ensureMultiframeBridge();
    LOGI("MULTIFRAME_EXPERIMENTAL enabled=%s", multiframeWanted_ ? "true" : "false");
}
void SessionEngine::setHdrPlusHeadroomMaxEv(float maxEv) {
    const float floor = std::isfinite(maxEv) ? std::clamp(maxEv, -4.0f, 0.0f) : 0.0f;
    hdrHeadroomMaxEv_.store(floor, std::memory_order_relaxed);
    if (!cameraControls_.controller()) return;
    cameraControls_.controller()->setSensitivityCalibrationWanted(floor < 0.0f);
    // Off: drop the headroom now; on: the meter sets it from the next frames.
    if (!(floor < 0.0f)) cameraControls_.controller()->setHdrHeadroomEv(0.0f);
    LOGI("HDRPLUS_BRACKET headroomMaxEv=%.1f", floor);
}
rawr::local_tone::LiftNoise SessionEngine::liftNoiseFor(const metadata::FrameMetadataSnapshot& m, float renderGain,
                                                        std::uint32_t frames) noexcept {
    rawr::local_tone::LiftNoise n{};
    n.renderGain = renderGain;
    n.frames = std::max<std::uint32_t>(1u, frames);
    float shot = 0.0f, read = 0.0f;
    if (develop::rendered::resolveDenoiseNoise(m, shot, read)) {
        n.shot = shot;
        n.read = read;
    }
    return n;
}
void SessionEngine::setLocalTone(float shadowsEv, float highlightsEv, float sigma, unsigned coarsestMip, bool boostLocalContrast,
                                 float shadowDetail) {
    const float ev = std::isfinite(shadowsEv) && shadowsEv > 0.0f
                         ? std::clamp(shadowsEv, rawr::local_tone::kMinShadowsEv, rawr::local_tone::kMaxShadowsEv)
                         : 0.0f;
    localToneHighlightsEv_.store(std::isfinite(highlightsEv) ? std::clamp(highlightsEv, rawr::local_tone::kMinHighlightsEv, rawr::local_tone::kMaxHighlightsEv) : 2.0f, std::memory_order_relaxed);
    localToneSigma_.store(std::isfinite(sigma) ? std::clamp(sigma, 3.0f, 5.0f) : 5.0f, std::memory_order_relaxed);
    localToneMip_.store(std::clamp(coarsestMip, 6u, 8u), std::memory_order_relaxed);
    localToneBoost_.store(boostLocalContrast, std::memory_order_relaxed);
    localToneDetail_.store(std::isfinite(shadowDetail) ? std::clamp(shadowDetail, 0.0f, 1.0f) : 0.75f, std::memory_order_relaxed);
    localToneShadowsEv_.store(ev, std::memory_order_relaxed);
    LOGI("LOCAL_TONE shadowsEv=%.2f", ev);
}
float SessionEngine::reportedHeadroomEvFor(const metadata::FrameMetadataSnapshot& metadata) const {
    const auto* controller = cameraControls_.controller();
    return controller ? controller->hdrHeadroomEvFor(metadata.aeMode, metadata.aeCompensationSteps) : 0.0f;
}
float SessionEngine::hdrHeadroomEvFor(const metadata::FrameMetadataSnapshot& metadata) const {
    // Rawr AE (AE OFF frames) carries its own headroom; Camera2 AE reports it through compensation steps instead.
    if (metadata.aeMode == 0)
        if (const auto rawr = pipelineCallbacks_.rawrHeadroomEv()) return *rawr;
    if (const auto lift = pipelineCallbacks_.normalizedLiftEv(metadata.timestampNs)) return -*lift;
    return reportedHeadroomEvFor(metadata);
}
void SessionEngine::setPersistentEngineEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(mu_);
    capture_.multiframe().setPersistentEngineEnabled(enabled);
    LOGI("PERSISTENT_ENGINE enabled=%s", enabled ? "true" : "false");
}
uint32_t SessionEngine::preparedBracketFrameCount() {
    std::lock_guard<std::mutex> lock(mu_);
    return capture_.multiframe().preparedBracketFrameCount();
}
void SessionEngine::setRextureBracketEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(mu_);
    capture_.multiframe().setRextureBracketEnabled(enabled);
}
uint32_t SessionEngine::prepareExperimentalMultiframe(uint32_t maxFrames, uint32_t longFrames, bool bracket,
                                                     bool quadMerge) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        multiframePressInFlight_ = true;
    }
    const auto frames = collectMultiframeBurst(maxFrames, longFrames, bracket, quadMerge);
    // Fewer than two frames is no merge: nothing further is started or cancelled. Otherwise the press ends in
    // startPreparedMultiframeCapture or cancelPreparedMultiframeCapture.
    if (frames < 2u) {
        std::lock_guard<std::mutex> lock(mu_);
        multiframePressInFlight_ = false;
        applyMultiframeSwitchLocked();
    }
    return frames;
}
uint32_t SessionEngine::collectMultiframeBurst(uint32_t maxFrames, uint32_t longFrames, bool bracket, bool quadMerge) {
    LOGI("MULTIFRAME_PREPARE maxFrames=%u longFrames=%u bracket=%d quad=%d", maxFrames, longFrames,
         bracket ? 1 : 0, quadMerge ? 1 : 0);
    // Rawr 17U fork: how the shot is metered and what the look does to the scene, as the shutter is pressed. A full-size
    // burst takes seconds, and by its end the phone is often lowered (18:01:23, 50 MP: the photo lost its shadows).
    const auto pressedNote = exposureNoteNow();
    const auto pressedDaylight = pipelineCallbacks_.daylight17u();
    {
        std::lock_guard<std::mutex> lock(mu_);
        pressedNote_ = pressedNote;
        pressedDaylight_ = pressedDaylight;
    }
    // Rawr 17U fork: whether the autofocus was searching at the press (af 1 or 3), for the log only.
    if (const auto* controller = cameraControls_.controller()) {
        const auto af = controller->autofocusNow();
        LOGI("PRESS_AUTOFOCUS af=%d searching=%d sinceMs=%lld", af.state, af.state == 1 || af.state == 3 ? 1 : 0,
             static_cast<long long>(af.sinceMs));
        LOGI("PRESS_FOCUS_CHECK %s", controller->focusNote().c_str());
    }
    // HDR+ Bracketed: when the shutter/gain limits would leave the long
    // frames too dark to help (they would be skipped), freeze their slots as
    // burst frames instead. Checked outside mu_ like other camera calls.
    // Long exposure (shutter past the viewfinder cap): the ZSL ring holds only
    // viewfinder frames, so the merge takes a burst
    // of post-shutter frames at that shutter (full-size stills below on a
    // capture-stream lens).
    if (const auto* controller = cameraControls_.controller()) {
        if (const auto exposure = controller->deferredCaptureExposure()) {
            if (!controller->hasFullSizeCapture())
                return prepareLongExposureBurst(maxFrames + longFrames, exposure->exposureTimeNs);
        }
    }
    // Flash Auto / On: the ring's frames are unlit, so the merge takes a burst of flash-lit frames instead.
    if (const auto* controller = cameraControls_.controller();
        controller && !controller->hasFullSizeCapture() && controller->flashStillArmed())
        return prepareFlashBurst(maxFrames);
    // Capture-stream lens: the ZSL ring holds only binned viewfinder frames;
    // the merge takes a burst of full-size stills requested now.
    if (const auto* controller = cameraControls_.controller(); controller && controller->hasFullSizeCapture()) {
        const uint32_t profileLimit = controller->fullSizeBurstLimit();
        const uint32_t cap = capture::fullSizeBurstCount(maxFrames + longFrames, profileLimit);
        LOGI("MULTIFRAME_FULL_SIZE_PLAN requested=%u profileLimit=%u effective=%u sequential=%d",
             maxFrames + longFrames, profileLimit, cap, controller->fullSizeBurstSequential() ? 1 : 0);
        // A lens whose HAL fails full-size bursts takes a single still instead.
        if (cap < 2u) {
            LOGI("MULTIFRAME_FULL_SIZE_SINGLE limit=%u", cap);
            return 0u;
        }
        return prepareFullSizeBurst(cap, quadMerge);
    }
    // Rawr 17U fork: HDR+ Bracketed (longFrames > 0) plans its own post-shutter frames; Ed's Bracket (#243,
    // bracket) is for Rexture only, so the two never meet.
    if (longFrames > 0u) {
        const auto* controller = cameraControls_.controller();
        const bool skipLong = controller && !controller->longFramesWorthwhile();
        if (skipLong) LOGI("MULTIFRAME_BRACKET_PRESKIP burst=%u long=%u", maxFrames + longFrames, longFrames);
        std::lock_guard<std::mutex> lock(mu_);
        bracketSkippedForPending_ = skipLong;
        uint32_t burst = std::min<uint32_t>(skipLong ? maxFrames + longFrames : maxFrames, capture::kMaxBurstFrames);
        // The streaming RAW ring enforces its own byte budget; do not impose a separate resolution-based count.
        return capture_.multiframe().prepareExperimentalMultiframeOnShutter(burst);
    }
    auto* controller = cameraControls_.controller();
    const bool fresh = controller && pipelineCallbacks_.rawrAeEngaged() && waitForFreshLens();
    const uint32_t limit = std::min<uint32_t>({maxFrames, capture::kMaxBurstFrames, framesSinceFocusLook()});
    if (controller && bracket) {
        if (pipelineCallbacks_.rawrAeEngaged()) return prepareLadderCapture(limit, fresh);
        LOGW("LADDER_SKIP reason=rawr_ae_off");
    }
    std::lock_guard<std::mutex> lock(mu_);
    auto& multiframe = capture_.multiframe();
    // Rawr 17U fork: with earlier photos still being made, leaves places for the next ones (QuickPhotos.h). Not while AUTO
    // TRIGGER is armed: the frame that fired must stay.
    const std::size_t keepFree = capture::AutoTrigger::instance().armed() ? 0u : capture::multiframe::quickPhotosKeep();
    const auto frames = multiframe.prepareExperimentalMultiframeOnShutter(limit, 0u, keepFree);
    return fresh && frames >= 2u ? multiframe.dropPreparedOffExposure(0.25) : frames;
}
// Rawr 17U fork: while the app looks for a fixed in-sensor zoom's focus (camera/IszFocusSearch.h) the lens sweeps: the photo waits for
// the end and some frames, and leaves out those from before. Returns how many it may take.
uint32_t SessionEngine::framesSinceFocusLook() {
    using namespace std::chrono_literals;
    constexpr uint32_t kAll = capture::kMaxBurstFrames;
    constexpr int64_t kLensMs = 120, kFrameMs = 34, kWantedMs = 420, kClearMs = 1200;
    const auto* controller = cameraControls_.controller();
    if (!controller) return kAll;
    const auto pressed = std::chrono::steady_clock::now();
    bool waited = false;
    // About to begin (a lens or a framing just taken): this long, no more, for a phone that does not stand still.
    while (controller->focusLookPending() && std::chrono::steady_clock::now() - pressed < 700ms) {
        waited = true;
        std::this_thread::sleep_for(15ms);
    }
    auto since = controller->msSinceFocusLook();
    while (since && *since < kWantedMs && std::chrono::steady_clock::now() - pressed < 4500ms) {
        waited = true;
        std::this_thread::sleep_for(15ms);
        since = controller->msSinceFocusLook();
    }
    if (!since || *since >= kClearMs) return kAll;
    const auto frames = uint32_t(std::clamp<int64_t>((*since - kLensMs) / kFrameMs, 2, kAll));
    LOGI("PRESS_FOCUS_LOOK waited=%d sinceMs=%lld frames=%u", waited ? 1 : 0, static_cast<long long>(*since), frames);
    return frames;
}
// Rawr 17U fork: FreshLensWait.h. Returns whether the press waited.
bool SessionEngine::waitForFreshLens() {
    using namespace std::chrono_literals;
    const auto pressed = std::chrono::steady_clock::now();
    const auto sincePress = [&] {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - pressed).count();
    };
    bool waited = false;
    double age = 0.0;
    while (true) {
        const auto lensAge = pipelineCallbacks_.lensAgeMs();
        if (!lensAge) break;
        age = *lensAge;
        if (!camera::FreshLensWait::waits(age, sincePress(), pipelineCallbacks_.rawrAeSettled(),
                                          pipelineCallbacks_.rawrAePendingEv()))
            break;
        waited = true;
        std::this_thread::sleep_for(15ms);
    }
    if (waited) LOGI("PRESS_FRESH_LENS waitMs=%.0f lensAgeMs=%.0f pendingEv=%.2f", sincePress(), age,
                     pipelineCallbacks_.rawrAePendingEv());
    return waited;
}
// Requests the ladder's frames (LadderPlan.h) with rawr AE held, and freezes the normal burst once they start to
// arrive: the requests queue behind the frames already in flight, and the last of those is the reference, one frame
// before the ladder. The ladder rides along with the normal burst and is merged with it (LadderMerge.h).
uint32_t SessionEngine::prepareLadderCapture(uint32_t limit, bool freshLens) {
    using namespace std::chrono_literals;
    auto* controller = cameraControls_.controller();
    if (!controller) return 0u;
    // AE well off its target: let it arrive first. Smaller errors shoot at once.
    constexpr double kShootNowEv = 1.0;
    const double pendingEv = pipelineCallbacks_.rawrAePendingEv();
    const bool waited = std::abs(pendingEv) > kShootNowEv;
    const auto pressed = std::chrono::steady_clock::now();
    while (waited && !pipelineCallbacks_.rawrAeSettled() && std::chrono::steady_clock::now() - pressed < 500ms)
        std::this_thread::sleep_for(20ms);
    struct Hold {
        SessionFrameCallbacks& callbacks;
        ~Hold() { callbacks.setRawrAeHold(false); }
    } hold{pipelineCallbacks_};
    pipelineCallbacks_.setRawrAeHold(true);
    // The last request needs a few frames to reach the ring.
    if (waited) std::this_thread::sleep_for(150ms);
    LOGI("LADDER_PRESS aePendingEv=%.2f waited=%d settled=%d waitMs=%.0f", pendingEv, waited ? 1 : 0,
         pipelineCallbacks_.rawrAeSettled() ? 1 : 0,
         std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - pressed).count());

    std::unique_lock<std::mutex> lock(mu_);
    bracketSkippedForPending_ = false;
    auto& multiframe = capture_.multiframe();
    const auto base = multiframe.newestRingMetadata();
    const auto freeSlots = multiframe.ladderFreeSlots(limit);
    std::vector<capture::multiframe::LadderFrame> plan;
    if (base) {
        lock.unlock();
        plan = controller->planLadderFrames(*base, freeSlots);
        lock.lock();
    }
    const auto collector = multiframe.armLadderFrames(static_cast<std::uint32_t>(plan.size()));
    if (!collector)
        LOGW("LADDER_SKIP reason=%s freeSlots=%u",
             freeSlots == 0u || !plan.empty() ? "ring" : "no_plan", freeSlots);
    const auto requestId = collector ? collector->requestId() : 0u;
    std::uint64_t firstLadderNs = 0;
    std::chrono::steady_clock::time_point submitted{};
    bool sent = false;
    if (collector) {
        lock.unlock();
        try {
            sent = controller->captureLadderFrames(requestId, plan);
            submitted = std::chrono::steady_clock::now();
            // A few frames in, so the normal frames ahead of them have all retired into the ring.
            if (sent) firstLadderNs = collector->waitForArrivals(3u, submitted + 2000ms);
        } catch (const std::exception& e) {
            LOGW("LADDER_ACQUIRE_FAIL %s", e.what());
        }
        lock.lock();
    }
    std::uint32_t normalCount = multiframe.prepareExperimentalMultiframeOnShutter(limit, firstLadderNs);
    if ((waited || freshLens) && normalCount >= 2u) normalCount = multiframe.dropPreparedOffExposure(0.25);
    if (!collector) return normalCount;
    const auto normalTimes = multiframe.preparedTimestampsNs();
    lock.unlock();
    std::vector<capture::multiframe::FrozenBurst> frames;
    try {
        if (sent && normalCount >= 2u) frames = collector->takeUntilIdle(submitted + 3000ms, 500ms);
    } catch (const std::exception& e) {
        LOGW("LADDER_ACQUIRE_FAIL %s", e.what());
    }
    controller->endLadderCapture();
    // Timing against the reference (the newest normal frame): did the queued frames arrive, and how far is the ladder?
    const std::uint64_t referenceNs = normalTimes.empty() ? 0u : normalTimes.back();
    const auto sinceReferenceMs = [&](std::uint64_t timestampNs) {
        return (double(timestampNs) - double(referenceNs)) * 1.0e-6;
    };
    if (referenceNs != 0u && base) {
        std::string gaps;
        for (std::size_t i = normalTimes.size() > 10u ? normalTimes.size() - 10u : 1u; i < normalTimes.size(); ++i) {
            char text[16];
            std::snprintf(text, sizeof(text), " %.0f", double(normalTimes[i] - normalTimes[i - 1u]) * 1.0e-6);
            gaps += text;
        }
        LOGI("LADDER_TIMING referenceAfterPressFrameMs=%.1f firstLadderMs=%.1f lastNormalGapsMs=%s",
             -sinceReferenceMs(base->timestampNs), firstLadderNs ? sinceReferenceMs(firstLadderNs) : std::nan(""),
             gaps.c_str());
    }
    // What each delivered frame reports against what was asked, in the request's ISO. A mismatch stays in the dump.
    const double perRequest = controller->rawrAeContext().reportedPerRequest;
    for (std::size_t i = 0; i < frames.size(); ++i) {
        if (frames[i].metadata.empty()) continue;
        const auto& m = frames[i].metadata.front();
        const double iso = double(m.sensitivity) / (perRequest > 0.0 ? perRequest : 1.0);
        const auto wantedNs = m.requestedExposureTimeNs.value_or(0);
        const auto wantedIso = m.requestedSensitivity.value_or(0);
        const double errorEv = wantedNs > 0 && wantedIso > 0 && m.exposureTimeNs > 0 && iso > 0.0
                                   ? std::log2(double(m.exposureTimeNs) * iso / (double(wantedNs) * double(wantedIso)))
                                   : std::nan("");
        LOGI("LADDER_FRAME i=%zu atMs=%.1f requestedNs=%lld requestedIso=%d reportedNs=%lld reportedIso=%.0f "
             "errorEv=%.2f match=%d",
             i, frames[i].refs.empty() ? std::nan("") : sinceReferenceMs(frames[i].refs.front().timestampNs),
             static_cast<long long>(wantedNs), wantedIso, static_cast<long long>(m.exposureTimeNs), iso, errorEv,
             std::abs(errorEv) <= 0.1 ? 1 : 0);
    }
    const double captureMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - pressed).count();
    lock.lock();
    multiframe.abandonBracket(requestId);
    const auto received = frames.size();
    const auto attached = multiframe.attachLadderFrames(std::move(frames), plan, captureMs);
    LOGI("LADDER_RESULT request=%llu normal=%u planned=%zu received=%zu attached=%u",
         static_cast<unsigned long long>(requestId), normalCount, plan.size(), received, attached);
    return multiframe.preparedFrameCount();
}
bool SessionEngine::stopLongExposureBurst() {
    std::shared_ptr<rawrcam::capture::multiframe::BracketCollector> collector;
    {
        std::lock_guard<std::mutex> lock(longBurstMu_);
        collector = longBurstCollector_.lock();
        longBurstCollector_.reset();
    }
    if (!collector) return false;
    // From apos-fandango's rawr-xiaomi14u (Night): stop the camera first (frames still exposing / queued are dropped), then end the wait: take()
    // returns the frames already in, and they merge as a shorter burst.
    if (auto* controller = cameraControls_.controller()) controller->abortLongExposure();
    collector->abandon();
    LOGI("MULTIFRAME_LONG_BURST_STOP request=%llu", static_cast<unsigned long long>(collector->requestId()));
    return true;
}
uint32_t SessionEngine::prepareLongExposureBurst(uint32_t maxFrames, int64_t exposureTimeNs) {
    auto* controller = cameraControls_.controller();
    if (!controller) return 0u;
    std::shared_ptr<rawrcam::capture::multiframe::BracketCollector> collector;
    {
        std::lock_guard<std::mutex> lock(mu_);
        collector = capture_.multiframe().armLongExposureBurst(std::min<uint32_t>(maxFrames, capture::kMaxBurstFrames));
    }
    if (!collector) return 0u;
    {
        std::lock_guard<std::mutex> lock(longBurstMu_);
        longBurstCollector_ = collector;
    }
    const auto requestId = collector->requestId();
    const auto abandon = [&] {
        std::lock_guard<std::mutex> lock(mu_);
        capture_.multiframe().abandonBracket(requestId);
    };
    if (!controller->captureLongExposure(requestId, nullptr, collector->expected())) {
        abandon();
        LOGW("MULTIFRAME_LONG_BURST_SUBMIT_FAIL request=%llu", static_cast<unsigned long long>(requestId));
        return 0u;
    }
    // The frames queue behind the preview requests in flight: allow each its
    // exposure plus a second.
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(int64_t(collector->expected()) * (exposureTimeNs / 1'000'000 + 1000));
    return adoptCollectedBurst(collector, deadline, "MULTIFRAME_LONG_BURST_FRAMES");
}
// Flash with the merge: a burst of lit frames (the camera keeps the flash on across them) instead of the ring's
// unlit frames. 0 means no usable burst, and the press falls back to a single flash still.
uint32_t SessionEngine::prepareFlashBurst(uint32_t maxFrames) {
    auto* controller = cameraControls_.controller();
    if (!controller) return 0u;
    std::shared_ptr<rawrcam::capture::multiframe::BracketCollector> collector;
    {
        std::lock_guard<std::mutex> lock(mu_);
        collector = capture_.multiframe().armLongExposureBurst(
            std::min<uint32_t>(maxFrames, capture::kMaxBurstFrames));  // the ring's free slots cap it further
    }
    if (!collector) {
        LOGW("MULTIFRAME_FLASH_BURST_NOT_ARMED maxFrames=%u", maxFrames);
        return 0u;
    }
    LOGI("MULTIFRAME_FLASH_BURST_ARMED request=%llu expected=%u", static_cast<unsigned long long>(collector->requestId()),
         collector->expected());
    const auto requestId = collector->requestId();
    const auto abandon = [&] {
        std::lock_guard<std::mutex> lock(mu_);
        capture_.multiframe().abandonBracket(requestId);
    };
    // Runs the precapture (pre-flash) and waits for AE before it submits the burst.
    if (!controller->captureFlash(requestId, collector->expected())) {
        abandon();
        LOGW("MULTIFRAME_FLASH_BURST_SUBMIT_FAIL request=%llu", static_cast<unsigned long long>(requestId));
        return 0u;
    }
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(3000 + int64_t(collector->expected()) * 250);
    // A frame the app drops (a stalled buffer) must not hold the shot for the whole deadline.
    return adoptCollectedBurst(collector, deadline, "MULTIFRAME_FLASH_BURST_FRAMES", std::chrono::milliseconds(600));
}
uint32_t SessionEngine::adoptCollectedBurst(
    const std::shared_ptr<rawrcam::capture::multiframe::BracketCollector>& collector,
    std::chrono::steady_clock::time_point deadline, const char* label, std::chrono::milliseconds idle) {
    const auto requestId = collector->requestId();
    auto taken = idle.count() > 0 ? collector->takeUntilIdle(deadline, idle) : collector->take(deadline);
    {
        std::lock_guard<std::mutex> lock(mu_);
        capture_.multiframe().abandonBracket(requestId);
    }
    rawrcam::capture::multiframe::FrozenBurst burst;
    for (auto& f : taken) {
        if (f.frames.size() != 1u || f.refs.size() != 1u || f.metadata.size() != 1u || f.colors.size() != 1u ||
            !f.snapshot)
            continue;
        if (!burst.snapshot)
            burst.snapshot = std::move(f.snapshot);
        else
            burst.extraSnapshots.push_back(std::move(f.snapshot));
        burst.refs.push_back(f.refs.front());
        burst.frames.push_back(f.frames.front());
        burst.metadata.push_back(std::move(f.metadata.front()));
        burst.colors.push_back(std::move(f.colors.front()));
    }
    LOGI("%s request=%llu expected=%u received=%zu", label, static_cast<unsigned long long>(requestId),
         collector->expected(), burst.frames.size());
    // Fewer than two frames is no merge: the press falls back to a single still.
    if (burst.frames.size() < 2u) return 0u;
    burst.referenceIndex = static_cast<std::uint32_t>(burst.frames.size() / 2u);
    burst.referenceMetadata = burst.metadata[burst.referenceIndex];
    burst.referenceColor = burst.colors[burst.referenceIndex];
    const auto prepared = static_cast<uint32_t>(burst.frames.size());
    std::lock_guard<std::mutex> lock(mu_);
    bracketSkippedForPending_ = true;  // the long frames are the burst
    return capture_.multiframe().adoptPreparedCapture(
               std::make_unique<rawrcam::capture::multiframe::PendingMultiframeCapture>(std::move(burst)))
               ? prepared
               : 0u;
}
// Rawr 17U fork: how the shot is metered as the shutter is pressed, for the photo's details.
tonemap::ExposureNote SessionEngine::exposureNoteNow() const {
    tonemap::ExposureNote note{};
    const auto* controller = cameraControls_.controller();
    if (!controller) return note;
    const auto context = controller->rawrAeContext();
    note.mode = context.manualActive ? 3 : !context.engaged ? 4 : std::clamp(context.mode, 0, 2);
    note.metering = context.spotActive ? 4 : std::clamp(context.config.metering, 0, 3);
    note.focusArea = context.focusArea ? 1 : 0;
    note.userEv = context.userEv;
    if (note.mode <= 2 && context.config.tuned17u) {
        const auto daylight = pipelineCallbacks_.daylight17u();
        note.tuned17u = 1;
        note.brightLiftEv = daylight.liftEv;
        note.sceneShadows = daylight.shadows;
        note.sceneRangeCut = daylight.rangeCut;
        note.sceneHighlightsCut = daylight.highlightsCut;
        note.sceneBlacksEv = daylight.blacksEv;
        note.sceneBlue = daylight.blue;
    }
    return note;
}
uint64_t SessionEngine::startPreparedMultiframeCapture(
    rawrcam::encoding::dng::DngCaptureContext baseDng, rawrcam::encoding::dng::DngCaptureContext mergedDng,
    rawrcam::capture::JpegCaptureRequest mergedJpeg, bool dumpRzslRequested,
    rawrcam::capture::multiframe::MultiframeTuning tuning,
    rawrcam::capture::multiframe::MultiframeBaseFrameMode baseFrameMode) {
    std::optional<rawrcam::capture::multiframe::BracketPlan> bracket;
    uint64_t requestId = 0;
    {
        std::lock_guard<std::mutex> lock(mu_);
        // HDR+ Bracketed: record the Camera2 AE exposure the underexposed ZSL
        // burst is lifted back to (unchanged reference exposure in manual).
        if (tuning.mergeAlgorithm == rawrcam::capture::multiframe::kMergeAlgorithmHdrPlusBracketed) {
            tuning.bracketCapture = 1u;
            // Their slots were frozen as burst frames at the shutter (or a
            // full-size burst has no binned long frames to take).
            if (bracketSkippedForPending_) tuning.bracketFrames = 0u;
            if (const auto reference = capture_.multiframe().preparedReferenceMetadata()) {
                const double exposure = rawrcam::capture::multiframe::linearExposure(*reference);
                tuning.aeLinearExposure = float(exposure * std::exp2(-double(hdrHeadroomEvFor(*reference))));
            }
        }
        // Noise limit for the merge: the reference frame's noise model at
        // its render gain over the frames merged (burst plus any
        // post-shutter frames). HDR+ Bracketed merges its long frames with
        // weight equal to their exposure over the reference (up to
        // HdrPlusFrequencyRecorder::kBracketMaxWeight), so each counts as
        // that many reference frames, not as one: the shadows are far cleaner
        // than the plain count says, and the lift may go further.
        auto tone = look_.toneParams();
        rawr::local_tone::LiftNoise noise{};
        if (const auto reference = capture_.multiframe().preparedReferenceMetadata()) {
            std::uint32_t frames = capture_.multiframe().preparedFrameCount();
            if (tuning.mergeAlgorithm == rawrcam::capture::multiframe::kMergeAlgorithmHdrPlusBracketed && tuning.bracketFrames > 0u) {
                // The capture plan's long frame exposure (MultiframeCaptureCoordinator): the setting over AE, plus the burst's
                // headroom, at least +1 EV over the burst; the merge weights it by that ratio up to 16.
                const double refExposure = rawrcam::capture::multiframe::linearExposure(*reference);
                const float liftEv = tuning.aeLinearExposure > 0.0f && refExposure > 0.0
                                         ? std::max(0.0f, float(std::log2(double(tuning.aeLinearExposure) / refExposure)))
                                         : 0.0f;
                const float longEv = std::clamp(liftEv + std::max(0.0f, tuning.longFrameEv), 1.0f, 6.0f);
                const float weight = std::min(std::exp2(longEv), 16.0f);
                frames += std::uint32_t(std::lround(float(tuning.bracketFrames) * weight));
            }
            noise = liftNoiseFor(*reference, pipelineCallbacks_.postGainFor(*reference) * std::exp2(tone.exposureEV),
                                 frames);
        }
        applyAutoKey(tone, noise);
        tone.exposureNote = pressedNote_;
        if (mergedJpeg.develop.look) {  // as requestRawStillCapture
            const auto& daylight = pressedDaylight_;
            tonemap_integration::addSceneTone(*mergedJpeg.develop.look, daylight.shadows, daylight.rangeCut,
                                                  daylight.highlightsCut, daylight.blacksEv);
            tonemap_integration::addSceneBlue(*mergedJpeg.develop.look, daylight.blue);
        }
        if (baseDng.captureTone) {
            auto capturedTone = std::make_shared<tonemap::TonemapParams>(*baseDng.captureTone);
            applyAutoKey(*capturedTone, noise);
            capturedTone->exposureNote = tone.exposureNote;
            baseDng.captureTone = std::move(capturedTone);
        }
        if (mergedDng.captureTone) {
            auto capturedTone = std::make_shared<tonemap::TonemapParams>(*mergedDng.captureTone);
            applyAutoKey(*capturedTone, noise);
            capturedTone->exposureNote = tone.exposureNote;
            mergedDng.captureTone = std::move(capturedTone);
        }
        baseDng.autoKeyEv = tone.adaptiveTone.liftEv;
        mergedDng.autoKeyEv = baseDng.autoKeyEv;
        requestId = capture_.multiframe().startPreparedMultiframeCapture(
            std::move(baseDng), std::move(mergedDng), std::move(mergedJpeg), dumpRzslRequested, tuning, baseFrameMode,
            tone, look_.requestedFilmEnabled(), look_.filmLook(), &bracket);
        multiframePressInFlight_ = false;
        applyMultiframeSwitchLocked();
    }
    // HDR+ bracketed: the dark frames are one-shot camera requests, submitted
    // outside mu_ like every other camera control call.
    if (requestId != 0u && bracket) {
        auto* controller = cameraControls_.controller();
        const bool submitted =
            controller && controller->captureExposureBracket(bracket->requestId, bracket->baseExposureTimeNs,
                                                             bracket->baseSensitivity, bracket->evOffsets);
        if (!submitted) {
            LOGW("MULTIFRAME_BRACKET_SUBMIT_FAIL request=%llu", static_cast<unsigned long long>(bracket->requestId));
            std::lock_guard<std::mutex> lock(mu_);
            capture_.multiframe().abandonBracket(bracket->requestId);
        }
    }
    return requestId;
}
void SessionEngine::cancelPreparedMultiframeCapture() {
    std::lock_guard<std::mutex> lock(mu_);
    bracketSkippedForPending_ = false;
    capture_.multiframe().cancelPreparedMultiframeCapture();
    multiframePressInFlight_ = false;
    applyMultiframeSwitchLocked();
}

}  // namespace rawrcam::session
