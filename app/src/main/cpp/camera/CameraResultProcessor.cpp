#include "camera/CameraResultProcessor.h"

#include <cstdlib>
#include <utility>

#include "camera/CameraResultReader.h"
#include "diagnostics/logging/RuntimeTraceRecorder.h"
#include "metadata/CameraMetadataReader.h"
#include "imaging/LoficGrab.h"
#ifdef __ANDROID__
#include <sys/system_properties.h>

#include "video/RawVideoWriter.h"  // Rawr 17U fork: RAW video
#endif
#include "metadata/MetadataDiagnostics.h"

namespace rawrcam::camera {
namespace {
bool isXiaomi17Ultra() {
#ifdef __ANDROID__
    static const bool match = [] {
        char device[PROP_VALUE_MAX] = {};
        __system_property_get("ro.product.device", device);
        return std::string(device) == "nezha";
    }();
    return match;
#else
    return false;
#endif
}
}  // namespace
void CameraResultProcessor::reset() {
    resultState_.reset();
    loficRecovery_ = {};
    metadataLogCount_ = frameOrdinal_ = 0;
    callbackAuditCount_ = rejectAuditCount_ = acceptAuditCount_ = 0;
}
void CameraResultProcessor::auditCallback(uint64_t callbackGeneration, uint64_t generation, bool active,
                                          bool hasContext, bool hasResult) {
    if (callbackAuditCount_++ >= 6) return;
    diag("PIPELINE_CAPTURE_RESULT_CALLBACK callbackGeneration=" + std::to_string(callbackGeneration) +
         " currentGeneration=" + std::to_string(generation) + " active=" + (active ? "true" : "false") +
         " hasCameraContext=" + (hasContext ? "true" : "false") + " hasResult=" + (hasResult ? "true" : "false"));
}
CameraResultActions CameraResultProcessor::process(const CameraRequest* requestCopy, const ACameraMetadata* result,
                                                   CameraControlState& control,
                                                   const metadata::CameraContextMetadataPtr& cameraContext,
                                                   const std::optional<LevelOverride>& viewfinderLevels,
                                                   const std::optional<LevelOverride>& photoLevels, bool photoStream,
                                                   bool sensorModeOverridden, uint64_t latestSubmittedRequestSerial) {
    CameraResultActions actions{};
    const auto requestObservation = readCameraRequestObservation(requestCopy);
    const auto* provenance = requestObservation.provenance ? &*requestObservation.provenance : nullptr;

    std::string error;
    // Colour from the last valid frame of this camera context when the result has none.
    const bool fallbackUsable = lastColor_ && lastColor_->cameraContext == cameraContext;
    auto frame = metadata::readFrameMetadataSnapshot(result, cameraContext, frameOrdinal_ + 1, &error,
                                                     fallbackUsable ? &*lastColor_ : nullptr);
    const auto& staticLevels = metadata::isCaptureStreamStill(photoStream, provenance ? provenance->optimizedStillRequestId : 0)
                                   ? photoLevels : viewfinderLevels;
    if (frame && staticLevels) {
        frame->blackLevelPhysicalRggb = staticLevels->blackRggb;
        frame->effectiveWhiteLevel = staticLevels->white;
        frame->effectiveWhiteLevelSource = metadata::EffectiveWhiteLevelSource::ProfileStatic;
    }
    // Rawr 17U fork: a daylight frame whose shading map has no vignetting in it (LensShadingRepair.h).
    if (frame && cameraContext && isXiaomi17Ultra()) {
        const int slot = LensShadingRepair::slot(cameraContext->cameraId, cameraContext->lensId);
        const bool own = shadingRepair_.hasLast(slot);
        const float weight = shadingRepair_.apply(slot, frame->lensShadingMap, frame->lensShadingMapWidth,
                                                  frame->lensShadingMapHeight, frame->exposureTimeNs, frame->sensitivity);
        if ((weight > 0.0f) != shadingRepaired_) {
            shadingRepaired_ = weight > 0.0f;
            diag("CAMERA_LENS_SHADING_FLAT lens=" + cameraContext->lensId + " repaired=" +
                 std::to_string(int(shadingRepaired_)) + " weight=" + std::to_string(weight) +
                 " from=" + (own ? "last" : "built-in"));
        }
    }
    // Rawr 17U fork: Auto's red held to sunlight's in strong light (SunlightWhiteBalance.h). By the mode the user chose:
    // a full-size still holds the viewfinder's gains with the camera's own Auto off.
    if (frame && cameraContext && isXiaomi17Ultra() && control.whiteBalanceMode == WhiteBalanceControlMode::Auto) {
        const auto lens = sunlightWhiteBalance(cameraContext->cameraId);
        const float asked = frame->colorCorrectionGainsRggb[0];
        const bool limited = limitSunlightRed(frame->colorCorrectionGainsRggb, lens,
                                              sunlightWeight(frame->exposureTimeNs, frame->sensitivity, lens.aperture));
        if (limited) {
            const auto& g = frame->colorCorrectionGainsRggb;
            const float green = 0.5f * (g[1] + g[2]);
            frame->neutralColorPoint = {green / g[0], 1.0f, green / g[3]};
            frame->hasNeutralColorPoint = true;
        }
        if (limited != sunlightRedLimited_) {
            sunlightRedLimited_ = limited;
            diag("CAMERA_SUNLIGHT_WB lens=" + cameraContext->lensId + " limited=" + std::to_string(int(limited)) +
                 " asked=" + std::to_string(asked) + " red=" + std::to_string(frame->colorCorrectionGainsRggb[0]) +
                 " blue=" + std::to_string(frame->colorCorrectionGainsRggb[3]));
        }
    }
    // Rawr 17U fork (Minh, Dec 27): a lens switch keeps the white shown and eases to the new lens's (LensHandover.h).
    if (frame && cameraContext && isXiaomi17Ultra()) {
        if (control.whiteBalanceMode != WhiteBalanceControlMode::Auto) {
            whiteCarry_.reset();
        } else {
            const bool still = frame->optimizedStillRequestId.value_or(0) != 0 || (provenance && provenance->optimizedStillRequestId != 0);
            const auto own = frame->colorCorrectionGainsRggb;
            const bool carried =
                still ? whiteCarry_.camera() == cameraContext->cameraId && whiteCarry_.blend(frame->timestampNs, frame->colorCorrectionGainsRggb)
                      : whiteCarry_.apply(cameraContext->cameraId, frame->timestampNs, frame->colorCorrectionGainsRggb,
                                          LensHandoverNote::instance().get().to == cameraContext->cameraContextGeneration,
                                          cameraContext->cameraContextGeneration);
            if (carried) {
                const auto& g = frame->colorCorrectionGainsRggb;
                const float green = 0.5f * (g[1] + g[2]);
                frame->neutralColorPoint = {green / g[0], 1.0f, green / g[3]};
                frame->hasNeutralColorPoint = true;
                if (whiteCarry_.startedAt(frame->timestampNs))
                    diag("CAMERA_HANDOVER_WB lens=" + cameraContext->lensId + " own=" + std::to_string(own[0]) + "/" +
                         std::to_string(own[3]) + " start=" + std::to_string(g[0]) + "/" + std::to_string(g[3]));
            }
        }
    }
#ifdef __ANDROID__
    // Rawr 17U fork: RAW video keeps each frame's levels and colour with the frame (the converter's DNG tags).
    if (frame && video::RawVideoWriter::instance().active()) {
        std::array<float, 3> neutral = frame->neutralColorPoint;
        if (!frame->hasNeutralColorPoint) {
            const auto& g = frame->colorCorrectionGainsRggb;
            const float green = 0.5f * (g[1] + g[2]);
            neutral = {g[0] > 0 ? green / g[0] : 0.0f, 1.0f, g[3] > 0 ? green / g[3] : 0.0f};
        }
        video::RawVideoWriter::instance().offerMeta(int64_t(frame->timestampNs), frame->blackLevelPhysicalRggb,
                                                    frame->effectiveWhiteLevel, neutral, frame->sensitivity,
                                                    frame->exposureTimeNs, &frame->lensShadingMap,
                                                    frame->lensShadingMapWidth, frame->lensShadingMapHeight);
    }
#endif
    if (frame && cameraContext && cameraContext->rawPacked14) {
        // LOFIC photos: the frame's ISO, shutter and as-shot neutral (else the inverse of the AWB gains).
        std::array<float, 3> neutral = frame->neutralColorPoint;
        if (!frame->hasNeutralColorPoint) {
            const auto& g = frame->colorCorrectionGainsRggb;
            const float green = 0.5f * (g[1] + g[2]);
            neutral = {g[0] > 0 ? green / g[0] : 0.0f, 1.0f, g[3] > 0 ? green / g[3] : 0.0f};
        }
        const imaging::LoficRequest command{
            provenance ? provenance->requestSerial : 0,
            requestObservation.exposureTimeNs.value_or(provenance ? provenance->requestedExposureTimeNs : 0),
            requestObservation.sensitivity.value_or(provenance ? provenance->requestedSensitivity : 0),
            provenance && provenance->loficCapture};
        frame->loficExposureTransient = loficRecovery_.transient(
            command.capture, command.exposureNs, command.iso, frame->exposureTimeNs, frame->sensitivity,
            resultState_.sensitivityReportedPerRequest().value_or(1.0));
        imaging::LoficGrab::instance().offerResult(int64_t(frame->timestampNs), frame->sensitivity,
                                                   frame->exposureTimeNs, neutral, frame->lensShadingMap,
                                                   frame->lensShadingMapWidth, frame->lensShadingMapHeight, command);
    }
    if (frame) {
        frame->requestedExposureTimeNs = requestObservation.exposureTimeNs;
        frame->requestedSensitivity = requestObservation.sensitivity;
        if (provenance && provenance->optimizedStillRequestId != 0) {
            frame->optimizedStillRequestId = provenance->optimizedStillRequestId;
            actions.expectedStillFocus = provenance->stillFocusDistance;
        }
    }
    if (!frame) {
        if (rejectAuditCount_ < 6) {
            ++rejectAuditCount_;
            diag("PIPELINE_FRAME_METADATA_REJECT generation=" + std::to_string(cameraContext->cameraContextGeneration) +
                 " error=" + error);
        }
        if (metadataLogCount_ < 3) diag("FRAME_METADATA_REJECT error=" + error);
        return actions;
    }
    // Viewfinder results only: a still that borrowed colour must not seed it.
    if (!provenance || provenance->optimizedStillRequestId == 0) lastColor_ = *frame;
    if (acceptAuditCount_ < 6) {
        ++acceptAuditCount_;
        diag("PIPELINE_FRAME_METADATA_ACCEPTED generation=" + std::to_string(cameraContext->cameraContextGeneration) +
             " timestampNs=" + std::to_string(frame->timestampNs));
    }
    ++frameOrdinal_;
    auto observation = readCameraControlResult(result, control.capabilities, cameraContext->geometry);
#if defined(__ANDROID__) && !defined(NDEBUG)
    if (frame->loficExposureTransient || (cameraContext && cameraContext->rawPacked14 &&
                                         imaging::LoficGrab::instance().wanted())) {
        diag("LOFIC_RESULT ts=" + std::to_string(frame->timestampNs) +
             " serial=" + std::to_string(provenance ? provenance->requestSerial : 0) +
             " transient=" + std::to_string(frame->loficExposureTransient) +
             " af=" + std::to_string(observation.afState ? int(*observation.afState) : -1) +
             " focusD=" + std::to_string(observation.focusDistance.value_or(-1.0f)) +
             " t=" + std::to_string(frame->exposureTimeNs) + " iso=" + std::to_string(frame->sensitivity));
    }
#endif
    actions.requestAfMode = requestObservation.afMode;
    actions.resultAfMode = observation.afMode;
    actions.resultLensState = observation.lensState;
    const bool hadWbSeed = control.hasManualWhiteBalanceTransformSeed;
    const auto audit = resultState_.observe(control, *frame, std::move(observation), provenance,
                                            latestSubmittedRequestSerial, sensorModeOverridden);
    actions.manualWbSeeded = !hadWbSeed && control.hasManualWhiteBalanceTransformSeed &&
                             control.whiteBalanceMode == WhiteBalanceControlMode::ManualTempTint;
    if (audit) {
        if (audit->shouldLog) diag(describeCameraPriorityAudit(*audit));
        if (audit->fallbackToAuto) {
            const auto failedMode = control.exposureMode;
            diag("CAMERA_AE_PRIORITY_FALLBACK_TO_AUTO mode=" + std::to_string(static_cast<int>(failedMode)) +
                 " serial=" + std::to_string(provenance->requestSerial) +
                 " reason=" + (audit->priorityMismatch ? std::string("priority,") : std::string()) +
                 (audit->ownedAxisMismatch ? std::string("owned_axis,") : std::string()));
            actions.fallbackToAuto = true;
            rawrcam::diagnostics::RuntimeTraceRecorder::instance().record(
                rawrcam::diagnostics::RuntimeTraceStage::ExposureMode, frame->timestampNs, frame->frameOrdinal, -1,
                frame->exposureTimeNs, frame->sensitivity, 0x80000000u | static_cast<std::uint32_t>(failedMode),
                static_cast<std::int64_t>(ExposureControlMode::Auto), std::atoi(control.capabilities.cameraId.c_str()));
        }
    }
    if (metadataLogCount_ < 3) {
        diag(metadata::describe(*frame));
        ++metadataLogCount_;
    }
    actions.optimizedStill = provenance && provenance->optimizedStillRequestId != 0;
    actions.frame = std::move(frame);
    return actions;
}
}  // namespace rawrcam::camera
