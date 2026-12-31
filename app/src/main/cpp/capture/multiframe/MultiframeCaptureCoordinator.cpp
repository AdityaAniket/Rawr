#include "capture/multiframe/MultiframeCaptureCoordinator.h"
#include "capture/single/AutoTrigger.h"

#include <android/log.h>
#include <sys/system_properties.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "capture/CaptureRequest.h"
#include "capture/multiframe/BracketExposure.h"
#include "capture/multiframe/LadderPlan.h"
#include "capture/multiframe/MergeExposure.h"
#include "diagnostics/logging/RuntimeTraceRecorder.h"
#include "imaging/FrameLimits.h"
#include "vulkan/VulkanContext.h"
#include "zsl_ring_store.h"
namespace rawrcam::capture::multiframe {
namespace {
constexpr const char* kTag = "RawrCamNative";
constexpr std::size_t kMultiframeCaptureFrames = 30u;
// A copied RAW slot becomes snapshot-ready only when its preview fence retires.
// Keep one slot of headroom per in-flight preview frame so shutter capture can
// obtain 30 ready frames without waiting on or starving the realtime pipeline.
constexpr std::size_t kMultiframeRingFrames = kMultiframeCaptureFrames + rawrcam::imaging::kRealtimeFramesInFlight;
// Extra ring slots while the ladder capture is on: its frames plus two for the preview.
constexpr std::size_t kLadderRingSlots = kMaxLadderFrames + 2u;
// The ring is uncompressed RAW16 on the GPU. Its byte budget is the footprint
// tuned on a 12.5 MP sensor; larger sensors get fewer frames, never more memory.
constexpr std::uint64_t kMultiframeRingByteBudget =
    static_cast<std::uint64_t>(kMultiframeRingFrames) * 4096u * 3072u * sizeof(uint16_t);
std::size_t multiframeRingFrames(uint32_t width, uint32_t height) {
    const std::uint64_t frameBytes = static_cast<std::uint64_t>(width) * height * sizeof(uint16_t);
    const std::size_t minimum = 2u + rawrcam::imaging::kRealtimeFramesInFlight;
    if (frameBytes == 0) return minimum;
    return std::clamp<std::size_t>(static_cast<std::size_t>(kMultiframeRingByteBudget / frameBytes), minimum,
                                   kMultiframeRingFrames);
}

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, kTag, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, kTag, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, kTag, __VA_ARGS__)
}  // namespace
MultiframeCaptureCoordinator::MultiframeCaptureCoordinator(vulkan::VulkanContext& context, std::mutex& queueMutex,
                                                           std::string filesDir, PostGain postGain)
    : vulkanContext_(context),
      postGainFor_(std::move(postGain)),
      mfsrService_(std::make_unique<MfsrCaptureService>(context, queueMutex, std::move(filesDir))) {}
MultiframeCaptureCoordinator::~MultiframeCaptureCoordinator() { shutdown(); }

void MultiframeCaptureCoordinator::recordFrame(VkCommandBuffer command, VkImage rawCopy, uint64_t timestampNs,
                                               const metadata::FrameMetadataSnapshot& metadata,
                                               const color::FrameColorTransform& color) {
    if (suspendedForRecording()) return;
    if (multiframeFrameRing_) multiframeFrameRing_->observeSubmit(command, rawCopy, timestampNs, metadata, color);
}
void MultiframeCaptureCoordinator::recordFrameFromBuffer(VkCommandBuffer command, VkBuffer rawBuffer,
                                                         uint32_t rowLengthPixels, uint64_t timestampNs,
                                                         const metadata::FrameMetadataSnapshot& metadata,
                                                         const color::FrameColorTransform& color) {
    if (suspendedForRecording()) return;
    if (multiframeFrameRing_)
        multiframeFrameRing_->observeSubmitFromBuffer(command, rawBuffer, rowLengthPixels, timestampNs, metadata, color);
}
bool MultiframeCaptureCoordinator::suspendedForRecording() {
    if (!suspended_) return false;
    // A merge still running would be waited for: later then.
    if ((recordingProbe_ && recordingProbe_()) || multiframeWorkActive()) return true;
    suspended_ = false;
    LOGI("MULTIFRAME_RESUMED raw=%ux%u reason=recording_over", config_.rawWidth, config_.rawHeight);
    configure(config_.rawWidth, config_.rawHeight, config_.cfa);
    return false;
}
void MultiframeCaptureCoordinator::configureFullSize(uint32_t width, uint32_t height, uint32_t cfa) {
    suspended_ = false;
    config_ = {width, height, cfa};
    configured_ = true;
    fullSizeOnly_ = true;
    resetZsl();
    // The service skips the warm arena when its layout would be several GiB:
    // a 50 MP frame needs ~3.1 GiB (HDR+ Quality) to ~3.4 GiB (Rexture)
    // before any input frame, and the system kills the app shortly after the
    // camera opens. Small (12.5 MP) geometries still warm as before.
    mfsrService_->configure(config_, experimentalMultiframeEnabled_);
}
void MultiframeCaptureCoordinator::configure(uint32_t width, uint32_t height, uint32_t cfa) {
    // Also with multiframe off for Video (Ed's #252): the merge engines are left alone while recording just the same.
    if (configured_ && !fullSizeOnly_ && !fullSizeExpected_ && recordingProbe_ && recordingProbe_()) {
        cancelPreparedMultiframeCapture();
        abandonActiveBracket();
        config_ = {width, height, cfa};
        suspended_ = true;
        LOGI("MULTIFRAME_SUSPENDED raw=%ux%u reason=lens_switch_recording", width, height);
        return;
    }
    suspended_ = false;
    config_ = {width, height, cfa};
    configured_ = true;
    fullSizeOnly_ = fullSizeExpected_;
    resetZsl();
    // A capture-stream route is sized by configureFullSize right after (a failed capture window fails the whole
    // camera start): the viewfinder-size ring (~0.8 GB at 12.5 MP) and warm arena would only be built to be torn down.
    if (fullSizeExpected_) return;
    initializeZslIfNeeded();
    mfsrService_->configure(config_, experimentalMultiframeEnabled_);
}
void MultiframeCaptureCoordinator::reset() noexcept {
    abandonActiveBracket();
    if (mfsrService_) mfsrService_->reset();
    resetZsl();
    configured_ = false;
    suspended_ = false;
    fullSizeOnly_ = false;
    config_ = {};
}
void MultiframeCaptureCoordinator::shutdown() noexcept {
    reset();
    mfsrService_.reset();
}
void MultiframeCaptureCoordinator::setExperimentalMultiframeEnabled(bool enabled) noexcept {
    if (experimentalMultiframeEnabled_ == enabled) return;
    experimentalMultiframeEnabled_ = enabled;
    if (suspended_) return;  // built for the lens in use once the recording is over
    // Live multiframe owns an uncompressed RAW16 GPU ring. RZSL persistence is a
    // separate opt-in compressed path and does not keep the RAW ring alive.
    resetZsl();
    if (experimentalMultiframeEnabled_) initializeZslIfNeeded();
    // Rawr 17U fork: back from Video, where a lens change may have let the merge engines go: ready for the first photo.
    if (experimentalMultiframeEnabled_ && configured_ && !fullSizeOnly_ && !mfsrService_->warm())
        mfsrService_->configure(config_, true);
}

void MultiframeCaptureCoordinator::setPersistZslRingEnabled(bool enabled) noexcept {
    if (persistZslRingEnabled_ == enabled) return;
    persistZslRingEnabled_ = enabled;
    rawrcam::diagnostics::RuntimeTraceRecorder::instance().record(rawrcam::diagnostics::RuntimeTraceStage::ZslRingState,
                                                                  0, 0, -1, 0, 0, enabled ? 1u : 0u, 0);
}

void MultiframeCaptureCoordinator::initializeZslIfNeeded() noexcept {
    if (!configured_ || fullSizeOnly_) return;
    try {
        if (experimentalMultiframeEnabled_ && !multiframeFrameRing_) {
            // The ladder capture pins its frames next to a full normal burst.
            const std::size_t ringFrames = multiframeRingFrames(config_.rawWidth, config_.rawHeight) +
                                           (rextureBracketEnabled_ ? kLadderRingSlots : 0u);
            // Rawr 17U fork (Dec 30): off unless `adb shell setprop debug.rawr.cpu_ring 1` (Ed's #263 has it on, 0 = off).
            // On the 17U, 25 frames, ten photos each way: finished 1.61 s with it, 1.65 s without. The frames are read
            // faster (0.26 against 0.57 s) but the backup is not done sooner (1.05 against 0.93 s), and the viewfinder's
            // copy takes about 2 ms more GPU a frame.
            char cpuRing[PROP_VALUE_MAX] = {};
            rawr::zsl_ring::StoreShader store;
            if (__system_property_get("debug.rawr.cpu_ring", cpuRing) > 0 && cpuRing[0] == '1')
                store = {reinterpret_cast<const std::uint32_t*>(zsl_ring_store_spv), zsl_ring_store_spv_size};
            multiframeFrameRing_ = std::make_unique<rawrcam::capture::multiframe::MultiframeFrameRing>(
                vulkanContext_.physicalDevice(), vulkanContext_.device(), config_.rawWidth, config_.rawHeight,
                ringFrames, store);
            ringCapacity_ = ringFrames;
            LOGI("MULTIFRAME_RING frames=%zu cpuReadable=%d", ringFrames,
                 multiframeFrameRing_->cpuReadable() ? 1 : 0);
            rawrcam::diagnostics::RuntimeTraceRecorder::instance().record(
                rawrcam::diagnostics::RuntimeTraceStage::ZslRingReady, 0, 0, -1, 0, 0,
                static_cast<uint32_t>(ringFrames), static_cast<int64_t>(multiframeFrameRing_->usedBytes()));
        }
    } catch (...) {
        multiframeFrameRing_.reset();
        rawrcam::diagnostics::RuntimeTraceRecorder::instance().record(
            rawrcam::diagnostics::RuntimeTraceStage::ZslRingRetireFail, 0, 0, -1, 0, 0, 1u, 0);
    }
}

void MultiframeCaptureCoordinator::retireFrame(uint64_t timestampNs) noexcept {
    if (!multiframeFrameRing_) return;
    const auto frameId = multiframeFrameRing_->markReadyForTimestamp(timestampNs);
    if (!frameId || !activeBracket_) return;
    const auto* metadata = multiframeFrameRing_->metadataFor(*frameId);
    if (!metadata || !metadata->optimizedStillRequestId ||
        *metadata->optimizedStillRequestId != activeBracket_->requestId())
        return;
    try {
        auto frame = multiframeFrameRing_->freezeFrame(*frameId);
        const bool accepted = frame && activeBracket_->offer(std::move(*frame));
        LOGI("MULTIFRAME_BRACKET_FRAME request=%llu accepted=%d exposureNs=%lld iso=%d",
             static_cast<unsigned long long>(activeBracket_->requestId()), accepted ? 1 : 0,
             static_cast<long long>(metadata->exposureTimeNs), metadata->sensitivity);
        // A frame that could not be pinned must not close the collector for later frames.
        if ((frame && !accepted) || activeBracket_->full()) activeBracket_.reset();
    } catch (const std::exception& e) {
        LOGE("MULTIFRAME_BRACKET_FRAME_FAIL %s", e.what());
    }
}

void MultiframeCaptureCoordinator::abandonActiveBracket() noexcept {
    if (activeBracket_) activeBracket_->abandon();
    activeBracket_.reset();
}

void MultiframeCaptureCoordinator::abandonBracket(std::uint64_t bracketRequestId) noexcept {
    if (activeBracket_ && activeBracket_->requestId() == bracketRequestId) abandonActiveBracket();
}

std::shared_ptr<BracketCollector> MultiframeCaptureCoordinator::armLongExposureBurst(std::uint32_t maxFrames) noexcept {
    if (suspended_ || !experimentalMultiframeEnabled_ || !multiframeFrameRing_ || pendingMultiframeCapture_ || config_.cfa > 3u) {
        LOGW("MULTIFRAME_LONG_BURST_REFUSED enabled=%d ring=%d pending=%d cfa=%u", experimentalMultiframeEnabled_ ? 1 : 0,
             multiframeFrameRing_ ? 1 : 0, pendingMultiframeCapture_ ? 1 : 0, config_.cfa);
        return nullptr;
    }
    // Pinned long frames share the ring with the preview frames in flight.
    const std::size_t capacity = multiframeRingFrames(config_.rawWidth, config_.rawHeight);
    const std::size_t free = capacity > rawrcam::imaging::kRealtimeFramesInFlight + 1u
                                 ? capacity - rawrcam::imaging::kRealtimeFramesInFlight - 1u
                                 : 0u;
    const auto frames = static_cast<std::uint32_t>(std::min<std::size_t>(maxFrames, free));
    if (frames < 2u) {
        LOGW("MULTIFRAME_LONG_BURST_SKIP freeSlots=%zu", free);
        return nullptr;
    }
    try {
        abandonActiveBracket();
        bracketHold_->opened.fetch_add(1, std::memory_order_acq_rel);
        activeBracket_ = std::make_shared<BracketCollector>(
            nextBracketRequestId_++, frames,
            [hold = bracketHold_] { hold->done.fetch_add(1, std::memory_order_acq_rel); });
        LOGI("MULTIFRAME_LONG_BURST_ARMED request=%llu frames=%u",
             static_cast<unsigned long long>(activeBracket_->requestId()), frames);
        return activeBracket_;
    } catch (...) {
        activeBracket_.reset();
        return nullptr;
    }
}

uint32_t MultiframeCaptureCoordinator::prepareExperimentalMultiframeOnShutter(uint32_t maxFrames,
                                                                               std::uint64_t beforeNs,
                                                                               std::size_t keepFree) noexcept {
    auto& trace = rawrcam::diagnostics::RuntimeTraceRecorder::instance();
    if (suspended_ || !experimentalMultiframeEnabled_ || !multiframeFrameRing_ || pendingMultiframeCapture_) {
        trace.record(rawrcam::diagnostics::RuntimeTraceStage::MultiframeTrigger, 0, 0, -1, 0, 0, 1u, 0);
        return 0u;
    }
    // The merge handles every 2x2 Bayer arrangement (codes 0..3); anything else
    // (e.g. MONO) has no CFA phases to merge, so say why instead of going quiet.
    if (config_.cfa > 3u) {
        trace.record(rawrcam::diagnostics::RuntimeTraceStage::MultiframeFail, 0, 0, -1, 0, 0, 5u, config_.cfa);
        LOGW("MULTIFRAME_UNAVAILABLE reason=cfa code=%u", config_.cfa);
        return 0u;
    }
    try {
        auto frozen = multiframeFrameRing_->freeze(maxFrames, beforeNs, keepFree);
        trace.record(rawrcam::diagnostics::RuntimeTraceStage::MultiframeSnapshot, 0, 0, -1, 0, 0,
                     static_cast<uint32_t>(frozen ? frozen->refs.size() : 0),
                     static_cast<int64_t>(multiframeFrameRing_->usedBytes()));
        if (!frozen) {
            trace.record(rawrcam::diagnostics::RuntimeTraceStage::MultiframeFail, 0, 0, -1, 0, 0, 4u, 0);
            return 0u;
        }
        auto pending = std::make_unique<rawrcam::capture::multiframe::PendingMultiframeCapture>();
        pending->snapshot = std::move(frozen->snapshot);
        pending->refs = std::move(frozen->refs);
        pending->frames = std::move(frozen->frames);
        pending->metadata = std::move(frozen->metadata);
        pending->colors = std::move(frozen->colors);
        pending->referenceIndex = frozen->referenceIndex;
        pending->referenceMetadata = frozen->referenceMetadata;
        pending->referenceColor = frozen->referenceColor;
        // Rawr 17U fork: AUTO TRIGGER on LIGHTNING - the base is the frame that fired (or the first after it; the
        // newest when it is not in the ring yet), not the middle one from before the flash.
        if (!pending->refs.empty()) {
            const std::uint64_t anchor =
                rawrcam::capture::AutoTrigger::instance().takeLightningAnchor(pending->refs.back().timestampNs);
            if (anchor != 0) {
                std::uint32_t index = static_cast<std::uint32_t>(pending->refs.size() - 1u);
                for (std::uint32_t i = 0; i < pending->refs.size(); ++i)
                    if (pending->refs[i].timestampNs >= anchor) { index = i; break; }
                pending->referenceIndex = index;
                pending->referenceMetadata = pending->metadata[index];
                pending->referenceColor = pending->colors[index];
                pending->anchorTimestampNs = anchor;
                LOGI("MULTIFRAME_BASEFRAME mode=lightning-anchor selected=%u/%zu anchorTs=%llu baseTs=%llu", index,
                     pending->refs.size(), static_cast<unsigned long long>(anchor),
                     static_cast<unsigned long long>(pending->refs[index].timestampNs));
            }
        }
        const uint32_t frameCount = static_cast<uint32_t>(pending->frames.size());
        if (keepFree != 0u)
            LOGI("MULTIFRAME_QUICK_PHOTOS frames=%u places=%zu unheld=%zu", frameCount, ringCapacity_,
                 multiframeFrameRing_->unheld());
        const std::uint64_t referenceId = pending->refs[pending->referenceIndex].frameId;
        pendingMultiframeCapture_ = std::move(pending);
        trace.record(rawrcam::diagnostics::RuntimeTraceStage::MultiframeTrigger, 0, referenceId, -1, 0, 0, 0u,
                     frameCount);
        return frameCount;
    } catch (const std::exception& e) {
        pendingMultiframeCapture_.reset();
        LOGE("MULTIFRAME_GPU_PREPARE_FAIL %s", e.what());
        return 0u;
    } catch (...) {
        pendingMultiframeCapture_.reset();
        LOGE("MULTIFRAME_GPU_PREPARE_FAIL unknown exception");
        return 0u;
    }
}

void MultiframeCaptureCoordinator::cancelPreparedMultiframeCapture() noexcept {
    abandonActiveBracket();
    pendingMultiframeCapture_.reset();
}
bool MultiframeCaptureCoordinator::adoptPreparedCapture(std::unique_ptr<PendingMultiframeCapture> capture) noexcept {
    if (!capture || capture->frames.size() < 2 || pendingMultiframeCapture_) return false;
    pendingMultiframeCapture_ = std::move(capture);
    return true;
}

std::string MultiframeCaptureCoordinator::pollMultiframeDngCompletion() { return mfsrService_->pollDngCompletion(); }

std::string MultiframeCaptureCoordinator::pollMultiframeJpegCompletion() { return mfsrService_->pollJpegCompletion(); }

uint64_t MultiframeCaptureCoordinator::startPreparedMultiframeCapture(
    rawrcam::encoding::dng::DngCaptureContext baseDng, rawrcam::encoding::dng::DngCaptureContext mergedDng,
    rawrcam::capture::JpegCaptureRequest mergedJpeg, bool dumpRzslRequested,
    rawrcam::capture::multiframe::MultiframeTuning tuning,
    rawrcam::capture::multiframe::MultiframeBaseFrameMode baseFrameMode, const tonemap::TonemapParams& tone,
    bool filmEnabled, const spektrafilm_native::FilmLook& filmLook, std::optional<BracketPlan>* bracketPlan) noexcept {
    // A rejected request closes its destinations as the contexts go out of scope.
    const bool jpegRequested = mergedJpeg.output.outputFd.valid();
    if (!pendingMultiframeCapture_ || (!baseDng.outputFd.valid() && !mergedDng.outputFd.valid() && !jpegRequested) ||
        (jpegRequested && (mergedJpeg.output.quality < 95 || mergedJpeg.output.quality > 100))) {
        pendingMultiframeCapture_.reset();
        return 0u;
    }

    // Admission must never throw out of this noexcept entry point: a failure
    // rejects the capture, and the contexts close their outputs on unwinding.
    std::shared_ptr<BracketCollector> collector;
    try {
        auto frozenTonemap = baseDng.captureTone ? *baseDng.captureTone : tone;
        frozenTonemap.aePostGain = postGainFor_(pendingMultiframeCapture_->referenceMetadata);
        // AE OFF bursts (rawr auto exposure; Manual's gain is 1x): the frozen
        // gain is the app's digital gain past analog ISO plus the smoothed
        // target residual. RAW samples stay unscaled; DNGs carry it.
        if (pendingMultiframeCapture_->referenceMetadata.aeMode == 0 && frozenTonemap.aePostGain > 0.0f) {
            const float gainEv = std::log2(frozenTonemap.aePostGain);
            if (std::abs(gainEv) > 1.0e-3f) {
                mergedDng.baselineExposureEV = mergedDng.baselineExposureEV.value_or(0.0f) + gainEv;
                baseDng.baselineExposureEV = baseDng.baselineExposureEV.value_or(0.0f) + gainEv;
            }
        }
        // HDR+ bracketed: arm a collector for the post-shutter frames (darker ones for the highlights first, then the
        // long frames). The caller submits the camera requests (outside the session lock); the spool worker waits for
        // the frames before the burst becomes durable.
        abandonActiveBracket();
        if (bracketPlan && tuning.mergeAlgorithm == kMergeAlgorithmHdrPlusBracketed &&
            (tuning.bracketFrames > 0u || tuning.underFrames > 0u)) {
            const auto& reference = pendingMultiframeCapture_->referenceMetadata;
            // Frozen frames stay pinned; the post-shutter frames need free ring slots
            // beyond the preview frames in flight.
            const std::size_t capacity = multiframeRingFrames(config_.rawWidth, config_.rawHeight);
            const std::size_t used = pendingMultiframeCapture_->frames.size() + rawrcam::imaging::kRealtimeFramesInFlight;
            // Where the ZSL burst sits against Camera2 AE (the headroom it took); the planned exposures follow from it.
            const double referenceExposure = linearExposure(reference);
            const float liftEv = tuning.aeLinearExposure > 0.0f && referenceExposure > 0.0
                                     ? std::max(0.0f, float(std::log2(double(tuning.aeLinearExposure) / referenceExposure)))
                                     : 0.0f;
            // Under frames feed the highlight layer. Their setting is EV under Camera2 AE, so against the ZSL reference it is
            // underEv + liftEv; a burst already that far down (within 3/4 EV of it) needs none.
            const float underRelEv = tuning.underEv + liftEv;
            const std::uint32_t wantUnder =
                tuning.underFrames > 0u && underRelEv <= -0.75f ? std::min<std::uint32_t>(tuning.underFrames, 2u) : 0u;
            const std::size_t freeSlots = capacity > used ? capacity - used : 0u;
            const auto frames =
                static_cast<std::uint32_t>(std::min<std::size_t>(std::size_t(wantUnder) + tuning.bracketFrames, freeSlots));
            const std::uint32_t underN = std::min(wantUnder, frames);
            const std::uint32_t longN = frames - underN;
            if (frames > 0u && reference.exposureTimeNs > 0 && reference.sensitivity > 0) {
                bracketHold_->opened.fetch_add(1, std::memory_order_acq_rel);
                collector = std::make_shared<BracketCollector>(
                    nextBracketRequestId_++, frames,
                    [hold = bracketHold_] { hold->done.fetch_add(1, std::memory_order_acq_rel); });
                BracketPlan plan{};
                plan.requestId = collector->requestId();
                plan.baseExposureTimeNs = reference.exposureTimeNs;
                plan.baseSensitivity = reference.sensitivity;
                // Long frames: the setting is EV over Camera2 AE (the user's
                // exposure in manual), so over the burst it adds the burst's
                // headroom; at least +1 EV over the burst so they add shadow signal.
                const float longEv = std::clamp(liftEv + std::max(0.0f, tuning.longFrameEv), 1.0f, 6.0f);
                plan.evOffsets.assign(underN, std::max(underRelEv, -6.0f));  // darker frames first, then the long ones
                plan.evOffsets.insert(plan.evOffsets.end(), longN, longEv);
                LOGI("MULTIFRAME_BRACKET_PLAN frames=%u under=%u underEv=%.2f long=%u longEv=%.2f headroomLift=%.2f "
                     "baseExposureNs=%lld baseIso=%d",
                     frames, underN, underN ? std::max(underRelEv, -6.0f) : 0.0f, longN, longEv, liftEv,
                     static_cast<long long>(plan.baseExposureTimeNs), plan.baseSensitivity);
                *bracketPlan = plan;
                pendingMultiframeCapture_->pendingBracket = collector;
                activeBracket_ = collector;
            } else {
                LOGW("MULTIFRAME_BRACKET_SKIP freeSlots=%u exposureNs=%lld iso=%d", frames,
                     static_cast<long long>(reference.exposureTimeNs), reference.sensitivity);
            }
        }
        const bool captureFilmEnabled = baseDng.captureFilm ? baseDng.captureFilmEnabled : filmEnabled;
        const auto captureFilm = baseDng.captureFilm ? *baseDng.captureFilm : filmLook;
        auto capture = std::move(pendingMultiframeCapture_);
        const uint64_t requestId =
            mfsrService_->start(std::move(capture), std::move(baseDng), std::move(mergedDng), std::move(mergedJpeg),
                                dumpRzslRequested, frozenTonemap, tuning, baseFrameMode, captureFilmEnabled, captureFilm);
        if (requestId == 0u) {
            // The service owned and closed the outputs on rejection; nothing pending remains.
            if (collector) abandonBracket(collector->requestId());
            if (bracketPlan) bracketPlan->reset();
            return 0u;
        }
        return requestId;
    } catch (const std::exception& e) {
        LOGW("MULTIFRAME_START_REJECTED %s", e.what());
    } catch (...) {
        LOGW("MULTIFRAME_START_REJECTED unknown");
    }
    pendingMultiframeCapture_.reset();
    if (collector) abandonBracket(collector->requestId());
    if (bracketPlan) bracketPlan->reset();
    return 0u;
}

void MultiframeCaptureCoordinator::resetZsl() noexcept {
    cancelPreparedMultiframeCapture();
    // Ring destruction waits its GPU copy fences before codec source buffers disappear.
    multiframeFrameRing_.reset();
}

void MultiframeCaptureCoordinator::commitFrame(uint64_t timestampNs) noexcept {
    if (multiframeFrameRing_) multiframeFrameRing_->commitTimestamp(timestampNs);
}
void MultiframeCaptureCoordinator::discardFrame(uint64_t timestampNs) noexcept {
    if (multiframeFrameRing_) multiframeFrameRing_->discardTimestamp(timestampNs);
}

void MultiframeCaptureCoordinator::setRextureBracketEnabled(bool enabled) noexcept {
    if (rextureBracketEnabled_ == enabled) return;
    rextureBracketEnabled_ = enabled;
    // The ring is sized when it is built.
    if (!experimentalMultiframeEnabled_ || suspended_) return;  // suspended (17U fork): built once the recording is over
    resetZsl();
    initializeZslIfNeeded();
}

std::uint32_t MultiframeCaptureCoordinator::preparedBracketFrameCount() const noexcept {
    const auto* burst = pendingMultiframeCapture_.get();
    return burst && burst->ladder ? static_cast<std::uint32_t>(burst->ladder->frames.size()) : 0u;
}

std::uint32_t MultiframeCaptureCoordinator::dropPreparedOffExposure(double toleranceEv) noexcept {
    auto* burst = pendingMultiframeCapture_.get();
    if (!burst || !burst->snapshot || burst->frames.empty()) return preparedFrameCount();
    const double newest = linearExposure(burst->metadata.back());
    if (!(newest > 0.0)) return preparedFrameCount();
    const bool newestIsReference = burst->referenceIndex + 1u == burst->frames.size();
    for (std::size_t i = 0; i < burst->frames.size() && burst->frames.size() > 2u;) {
        const double exposure = linearExposure(burst->metadata[i]);
        if (exposure > 0.0 && std::abs(std::log2(exposure / newest)) <= toleranceEv) {
            ++i;
            continue;
        }
        burst->snapshot->release(burst->refs[i].frameId);
        burst->refs.erase(burst->refs.begin() + i);
        burst->frames.erase(burst->frames.begin() + i);
        burst->metadata.erase(burst->metadata.begin() + i);
        burst->colors.erase(burst->colors.begin() + i);
    }
    burst->referenceIndex =
        static_cast<std::uint32_t>(newestIsReference ? burst->frames.size() - 1u : burst->frames.size() / 2u);
    burst->referenceMetadata = burst->metadata[burst->referenceIndex];
    burst->referenceColor = burst->colors[burst->referenceIndex];
    return preparedFrameCount();
}

std::uint32_t MultiframeCaptureCoordinator::ladderFreeSlots(std::uint32_t normalLimit) const noexcept {
    if (!multiframeFrameRing_) return 0u;
    // The ladder is requested before the normal burst is frozen, so this reserves what that freeze will pin.
    constexpr std::size_t inFlight = rawrcam::imaging::kRealtimeFramesInFlight;
    const auto baseFrames = multiframeRingFrames(config_.rawWidth, config_.rawHeight);
    const auto normal = std::min<std::size_t>(std::clamp<std::size_t>(normalLimit, 2u, kMultiframeCaptureFrames),
                                              baseFrames - inFlight);
    const auto reserved = normal + inFlight;
    return ringCapacity_ > reserved ? static_cast<std::uint32_t>(ringCapacity_ - reserved) : 0u;
}

std::optional<metadata::FrameMetadataSnapshot> MultiframeCaptureCoordinator::newestRingMetadata() noexcept {
    if (!multiframeFrameRing_) return std::nullopt;
    try {
        auto peek = multiframeFrameRing_->freeze(2u);
        if (!peek || peek->metadata.empty()) return std::nullopt;
        return peek->metadata.back();
    } catch (...) {
        return std::nullopt;
    }
}

std::vector<std::uint64_t> MultiframeCaptureCoordinator::preparedTimestampsNs() const {
    std::vector<std::uint64_t> out;
    if (!pendingMultiframeCapture_) return out;
    for (const auto& ref : pendingMultiframeCapture_->refs) out.push_back(ref.timestampNs);
    return out;
}

std::shared_ptr<BracketCollector> MultiframeCaptureCoordinator::armLadderFrames(std::uint32_t count) noexcept {
    if (!experimentalMultiframeEnabled_ || config_.cfa > 3u || pendingMultiframeCapture_ || !multiframeFrameRing_ ||
        count == 0u || count > ringCapacity_)
        return nullptr;
    try {
        abandonActiveBracket();
        activeBracket_ = std::make_shared<BracketCollector>(
            nextBracketRequestId_++, count, [hold = bracketHold_] { hold->done.fetch_add(1, std::memory_order_acq_rel); });
        bracketHold_->opened.fetch_add(1, std::memory_order_acq_rel);
        return activeBracket_;
    } catch (...) {
        return nullptr;
    }
}

std::uint32_t MultiframeCaptureCoordinator::attachLadderFrames(std::vector<FrozenBurst> frames,
                                                               const std::vector<LadderFrame>& plan,
                                                               double captureMs) noexcept {
    auto* burst = pendingMultiframeCapture_.get();
    if (!burst || burst->frames.empty()) return 0u;
    try {
        auto ladder = std::make_shared<LadderFrames>();
        ladder->plan = plan;
        ladder->captureMs = captureMs;
        for (auto& f : frames) {
            if (f.frames.size() != 1u || f.metadata.size() != 1u || !f.snapshot || f.refs.size() != 1u ||
                f.refs.front().width != burst->refs.front().width || f.refs.front().height != burst->refs.front().height)
                continue;
            ladder->pins.push_back(std::move(f.snapshot));
            ladder->frames.push_back(f.frames.front());
            ladder->metadata.push_back(std::move(f.metadata.front()));
        }
        const auto count = static_cast<std::uint32_t>(ladder->frames.size());
        if (count != 0u) burst->ladder = std::move(ladder);
        return count;
    } catch (...) {
        return 0u;
    }
}
}  // namespace rawrcam::capture::multiframe
