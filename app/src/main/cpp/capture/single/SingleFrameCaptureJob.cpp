#include "capture/single/SingleFrameCaptureJob.h"
#include "capture/single/TrailsSession.h"
#include "capture/single/CombineSession.h"

#include <android/log.h>
#include <unistd.h>

#include <chrono>

#include "capture/single/StillBinning.h"

namespace rawrcam::capture {
SingleFrameCaptureJob::SingleFrameCaptureJob(const vulkan::VulkanContext& vk, std::mutex& mutex, std::string filesDir,
                                             Diagnostic diagnostic)
    : diagnostic_(std::move(diagnostic)),
      journal_(diagnostic_),
      acquisition_(vk, journal_, diagnostic_),
      develop_(vk, mutex, filesDir, diagnostic_),
      outputs_(std::move(filesDir), diagnostic_) {}
SingleFrameCaptureJob::~SingleFrameCaptureJob() { shutdown(); }
uint64_t SingleFrameCaptureJob::requestRawStillCapture(encoding::dng::DngCaptureContext dng, JpegCaptureRequest jpeg) {
    // A rejected request closes its destinations as dng/jpeg go out of scope.
    if (!SingleFrameCaptureOutputs::validate(dng, jpeg) || detachedHqWorkActive()) {
        emit("RAW_STILL_CAPTURE_REQUEST_REJECTED reason=invalid_output_or_busy");
        return 0;
    }
    const uint64_t id = nextRequestId_++;
    if (!acquisition_.request(id)) {
        return 0;
    }
    const bool jpegRequested = jpeg.output.outputFd.valid();
    if (dng.compression == encoding::dng::DngCompression::Linear16 && !jpegRequested) {
        linearDngDevelopSpec_ = jpeg;
    } else {
        linearDngDevelopSpec_.reset();
    }
    pendingLinearDngFrame_.reset();
    journal_.freeze(dng, jpegRequested ? &jpeg : nullptr);
    outputs_.accept(std::move(dng), std::move(jpeg), jpegRequested);
    requestId_ = id;
    const auto* acceptedJpeg = outputs_.jpegRequest();
    emit("STILL_CAPTURE_REQUEST_ACCEPTED requestId=" + std::to_string(id) +
         " outputs=" + (jpegRequested ? std::string("dng+jpeg") : std::string("dng")) +
         " demosaic=" + (acceptedJpeg ? singleFrameDemosaicName(acceptedJpeg->develop.demosaicAlgorithm) : "NONE") +
         " pipelineDiagnostics=" +
         (acceptedJpeg && acceptedJpeg->develop.pipelineDiagnosticsEnabled ? "true" : "false") + " colorRender=" +
         (acceptedJpeg ? tonemap_integration::colorRenderProfileName(acceptedJpeg->develop.colorRenderProfile)
                       : "none") +
         " sameRawSnapshot=true");
    return id;
}
bool SingleFrameCaptureJob::deferSubmittedFrame(const metadata::FrameMetadataSnapshot& metadata,
                                                const color::FrameColorTransform& color,
                                                const tonemap::TonemapParams& tone, float gain, bool film,
                                                const spektrafilm_native::FilmLook& look) {
    const bool claimed = acquisition_.deferSubmittedFrame(metadata, color, tone, gain, film, look);
    if (acquisition_.metadataTimedOut()) failLensShadingTimeout();
    return claimed;
}
bool SingleFrameCaptureJob::beginDeferredSnapshot(AImage* image, AHardwareBuffer* ahb, uint64_t timestamp, int fence) {
    return acquisition_.beginDeferredSnapshot(image, ahb, timestamp, fence);
}
SingleMatchedFrameResult SingleFrameCaptureJob::processMatchedFrame(AImage* image, AHardwareBuffer* ahb, int fence,
                                                                    const metadata::FrameMetadataSnapshot& metadata,
                                                                    const color::FrameColorTransform& color,
                                                                    const tonemap::TonemapParams& tone, float gain) {
    auto result = acquisition_.processMatchedFrame(image, ahb, fence, metadata, color, tone, gain);
    if (acquisition_.metadataTimedOut()) failLensShadingTimeout();
    return result;
}
void SingleFrameCaptureJob::consumeAcquisition() {
    if (auto failure = acquisition_.takeFailure()) {
        __android_log_print(ANDROID_LOG_ERROR, "RawrCamNative", "RAW_STILL_SNAPSHOT_FAILED requestId=%llu reason=%s",
                            static_cast<unsigned long long>(requestId_), failure->c_str());
        outputs_.failDng(requestId_, "deferred_raw_snapshot_failed: " + *failure);
        if (outputs_.jpegRequest()) outputs_.failJpeg(requestId_, "deferred_raw_snapshot_failed");
        acquisition_.recycle();
        return;
    }
    if (auto ready = acquisition_.takeReady()) {
        journal_.reloadRaw(*ready);
        // NIGHT STAR TRAILS (from apos-fandango's Rawr X14U): an armed run also adds the frame to its running combine.
        TrailsSession::instance().offer(*ready);
        // Rawr 17U fork: DRIVE on DOUBLE / DIPTYCH keeps the set's two frames (CombineSession).
        CombineSession::instance().offer(*ready);
        emit("RAW_STILL_CAPTURE_SNAPSHOT_READY requestId=" + std::to_string(ready->frame->requestId) +
             " timestampNs=" + std::to_string(ready->frame->timestampNs) +
             " copyMs=" + std::to_string(ready->copyResult.copyMs) + " scheduling=after_preview_fence");
        startCapturedOutputs(std::move(*ready));
    }
}
void SingleFrameCaptureJob::startCapturedOutputs(SingleFrameSnapshot snapshot) {
    auto frame = std::const_pointer_cast<const imaging::RawSnapshot>(snapshot.frame);
    if (!frame) return;
    outputs_.resolveOutputGamut(snapshot.tonemapParams, snapshot.filmEnabled);
    outputs_.prepare(*frame, snapshot.tonemapParams, snapshot.aePostGain, snapshot.filmEnabled);
    const bool wantLinearDng = outputs_.wantsLinearDng();
    const JpegCaptureRequest* devSpec = outputs_.jpegRequest();
    if (!devSpec && wantLinearDng && linearDngDevelopSpec_) {
        devSpec = &*linearDngDevelopSpec_;
    }
    if (devSpec) {
        // 200 MP: the JPEG develops from a 50 MP binned copy; the DNG below keeps the full frame.
        auto developFrame = frame;
        if (frame->jpegBayer) {
            // Made from the block CFA before the remosaic (StillCfaRemosaic).
            developFrame = frame->jpegBayer;
            emit("STILL_JPEG_BINNED requestId=" + std::to_string(frame->requestId) + " raw=" +
                 std::to_string(frame->width) + "x" + std::to_string(frame->height) + " jpeg=" +
                 std::to_string(developFrame->width) + "x" + std::to_string(developFrame->height) + " source=blocks");
        } else if (jpegNeedsBinning(*frame)) {
            const auto start = std::chrono::steady_clock::now();
            developFrame = binBayerStill2x(*frame);
            const long long ms =
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
            emit("STILL_JPEG_BINNED requestId=" + std::to_string(frame->requestId) + " raw=" +
                 std::to_string(frame->width) + "x" + std::to_string(frame->height) + " jpeg=" +
                 std::to_string(developFrame->width) + "x" + std::to_string(developFrame->height) +
                 " ms=" + std::to_string(ms));
        }
        develop_.start(developFrame, snapshot.tonemapParams, snapshot.aePostGain, snapshot.filmEnabled,
                       snapshot.filmLook, *devSpec, wantLinearDng, wantLinearDng && !outputs_.jpegRequest());
    }
    if (wantLinearDng && devSpec) {
        pendingLinearDngFrame_ = frame;
    } else {
        if (!outputs_.startDng(frame, journal_.resolvedRecipe())) acquisition_.releaseFrame();
    }
}
void SingleFrameCaptureJob::advanceDng() {
    consumeAcquisition();
    if (outputs_.advanceDng()) acquisition_.releaseFrame();
}
void SingleFrameCaptureJob::advanceHq() {
    if (outputs_.advanceJpeg()) develop_.releasePixels();
    if (auto result = develop_.pollCompletion()) {
        if (pendingLinearDngFrame_) {
            auto linFrame = std::move(pendingLinearDngFrame_);
            pendingLinearDngFrame_.reset();
            linearDngDevelopSpec_.reset();
            bool started = false;
            if (result->completion.success && result->linearRgba16f && !result->linearRgba16f->empty()) {
                const auto wb = result->context ? result->context->whiteBalanceRgb
                                                : std::array<float, 3>{1.0f, 1.0f, 1.0f};
                started = outputs_.startLinearDng(linFrame, journal_.resolvedRecipe(),
                                                  std::move(result->linearRgba16f), result->completion.width,
                                                  result->completion.height, wb);
            } else {
                emit("LINEAR_DNG_FALLBACK_CFA requestId=" + std::to_string(result->completion.requestId));
                started = outputs_.startDngFallbackCfa(linFrame, journal_.resolvedRecipe());
            }
            if (!started) acquisition_.releaseFrame();
        }
        if (outputs_.jpegRequest()) {
            if (result->completion.filmFallbackMemory) {
                journal_.markFilmFallback();
                outputs_.failJpeg(result->completion.requestId, "film_memory_saved_as_dng", true);
                develop_.releasePixels();
            } else if (!outputs_.startJpeg(*result)) {
                develop_.releasePixels();
            }
        } else {
            develop_.releasePixels();
        }
    }
}
void SingleFrameCaptureJob::advance() {
    advanceDng();
    advanceHq();
}
std::string SingleFrameCaptureJob::pollDngCompletion() {
    advanceDng();
    return outputs_.pollDngCompletion();
}
std::string SingleFrameCaptureJob::pollJpegCompletion() {
    advanceHq();
    return outputs_.pollJpegCompletion();
}
bool SingleFrameCaptureJob::detachedHqWorkActive() const noexcept {
    return acquisition_.captureRequested() || acquisition_.busy() || outputs_.busy() || develop_.busy();
}
void SingleFrameCaptureJob::failLensShadingTimeout(const std::string& reason) {
    acquisition_.cancel(reason);
    outputs_.failDng(requestId_, reason);
    if (outputs_.jpegRequest()) outputs_.failJpeg(requestId_, reason);
}
void SingleFrameCaptureJob::cancelAcquisition(const std::string& reason) { failLensShadingTimeout(reason); }
void SingleFrameCaptureJob::cancelPendingDngBeforeIngressDestroy() {
    acquisition_.cancel("camera_ingress_destroyed");
    outputs_.cancelDng();
}
void SingleFrameCaptureJob::resetHqProcessing() noexcept {
    outputs_.resetJpeg();
    develop_.reset();
}
void SingleFrameCaptureJob::shutdown() noexcept {
    acquisition_.shutdown();
    cancelPendingDngBeforeIngressDestroy();
    outputs_.resetJpeg();
    develop_.shutdown();
}
void SingleFrameCaptureJob::recover(persistence::CaptureJob saved, const std::string& path, uint64_t id,
                                    encoding::OutputFd dng, encoding::OutputFd jpeg, bool jpegRequested,
                                    AAssetManager* assets) {
    saved.dng.outputFd = std::move(dng);
    saved.jpeg.output.outputFd = std::move(jpeg);
    journal_.setRecoveryPath(path);
    setAssetManager(assets);
    saved.frame.requestId = id;
    requestId_ = id;
    journal_.freeze(saved.dng, jpegRequested ? &saved.jpeg : nullptr);
    outputs_.accept(std::move(saved.dng), std::move(saved.jpeg), jpegRequested);
    SingleFrameSnapshot snapshot{std::make_shared<imaging::RawSnapshot>(std::move(saved.frame)),
                                 saved.tone,
                                 saved.gain,
                                 saved.filmEnabled,
                                 saved.film,
                                 {}};
    startCapturedOutputs(std::move(snapshot));
}

}  // namespace rawrcam::capture
