#include "develop/render/StillRenderSequence.h"

#include <android/log.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <vector>

#include <tonemap/TonemapEngine.h>
#include <tonemap/look/LookPixelStage.h>
#include <tonemap/look/LookTonemap.h>

#include "color/FilmExposure.h"
#include "color/UltraHdrParams.h"
#include "develop/DevelopSettings.h"
#include "develop/render/FilmRenderStage.h"
#include "develop/render/RenderReadback.h"

namespace rawrcam::develop::rendered {
namespace {
// The render exposure the Inpaint Opposed SDR tap compresses against.
float highlightToneGain(const RenderedStillContext& rendered) {
    // Film ignores tonemap render exposure; mirror its folded EV.
    return rendered.filmEnabled
               ? std::exp2(rawrcam::color::filmExposureEv(rendered.filmLook, rendered.tonemapParams.aePostGain,
                                                          rendered.tonemapParams.exposureEV))
               : std::max(rendered.tonemapParams.aePostGain, 1.0e-6f) * std::exp2(rendered.tonemapParams.exposureEV);
}

// A bracketed merge holds highlights far above white: compressed first and then pulled down again by the look's
// local tone, a lamp would end darker than its surround. There the SDR tap is taken after the Dynamic Range stage.
bool toneAfterDynamicRange(const RenderResources& resources, const RenderedStillContext& rendered) {
    return rendered.highlightHeadroom > 1.0f && resources.lookEngine();
}

void recordPostDemosaic(RenderResources& resources, RenderCommandSession& commands,
                        const RenderedStillContext& rendered, VkImage sourceImage, VkImageView sourceView,
                        VkImage clipStateImage, VkImageView clipStateView) {
    VkImageMemoryBarrier src{};
    src.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    src.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    src.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    src.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    src.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    src.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    src.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    src.image = sourceImage;
    src.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(commands.command(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &src);
    rawr::post::DenoiseRequest denoiseRequest{};
    denoiseRequest.strength = rendered.denoiseStrength;
    denoiseRequest.detail = rendered.denoiseDetail;
    denoiseRequest.forceY = rendered.denoiseForceY;
    denoiseRequest.maxScale = rendered.denoiseMaxScale;
    denoiseRequest.edgeK = rendered.denoiseEdgeK;
    denoiseRequest.wbColourAxes = rendered.denoiseWbColourAxes;
    denoiseRequest.noiseThresholdUv = rendered.denoiseNoiseThresholdUv;
    denoiseRequest.garrote = rendered.denoiseGarrote;
    denoiseRequest.shadingAwareNoise = rendered.denoiseShadingAware;
    denoiseRequest.noiseA = rendered.denoiseNoiseA;
    denoiseRequest.noiseB = rendered.denoiseNoiseB;
    denoiseRequest.noiseB2 = rendered.denoiseNoiseB2;
    denoiseRequest.noiseThreshold = rendered.denoiseNoiseThreshold;
    denoiseRequest.chroma = rendered.chromaDenoise;
    denoiseRequest.merged = rendered.chromaMerged;
    denoiseRequest.chromaNoiseCeiling = rendered.chromaNoiseCeiling;
    // One submission per wavelet tile: the whole-frame denoise is
    // ~400 ms of GPU work and stalled the viewfinder as one submit.
    resources.postDemosaic().setDenoiseTileBoundary([&] { commands.submitAndRestart("denoise-tile"); });
    resources.postDemosaic().setDeferColoroppTone(sdrToneTapUnused(rendered) ||
                                                   toneAfterDynamicRange(resources, rendered));
    try {
        resources.postDemosaic().record(
            commands.command(), sourceImage, sourceView, clipStateImage, clipStateView, rendered.whiteBalanceRgb,
            rendered.highlightReconstructionEnabled,
            rawr::post::StillDistortionCorrection{
                rendered.distortionCorrectionEnabled && rendered.hasLensCalibration, rendered.lensIntrinsic,
                rendered.lensDistortion,
                rendered.rationalLensDistortion ? rawr::post::StillDistortionCorrection::Model::Rational
                                                : rawr::post::StillDistortionCorrection::Model::Camera2,
                rendered.lensDistortionDenominator, rendered.lensOutputFocal, {0.0f, 0.0f}, 1.0f, rendered.lensMirror},
            commands.timingPool(), false, rendered.highlightReconstructionMethod, rendered.highlightThreshold,
            rendered.highlightCompression,
            highlightToneGain(rendered),
            rendered.lensShading.view(), rendered.cfaPattern, denoiseRequest, {}, rendered.sensorToLinearSrgb.data());
    } catch (...) {
        resources.postDemosaic().setDenoiseTileBoundary({});
        throw;
    }
    resources.postDemosaic().setDenoiseTileBoundary({});
    VkImageMemoryBarrier post{};
    post.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    post.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    post.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    post.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    post.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    post.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    post.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    post.image = resources.postDemosaic().outputImage();
    post.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(commands.command(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &post);
    // Bound each submission (post-demosaic, tone/film, gainmap+readback)
    // so the preview queue can run between them.
    commands.submitAndRestart("post-demosaic");
    if (rendered.chromaDenoise) {
        // The noise model the chroma denoise measured from this image (on the GPU: readable once the submission above has finished).
        const auto noise = resources.postDemosaic().lastMeasuredNoise();
        __android_log_print(ANDROID_LOG_INFO, "RawrCamNative",
                            "DENOISE_CHROMA_MEASURED requestId=%llu merged=%d valid=%d a=%.4g b=%.4g level=%.3f shading=%d dims=%ux%u "
                            "b/a=%.3g bmax=%.3g capped=%d ceiling=%.4g",
                            static_cast<unsigned long long>(rendered.requestId), rendered.chromaMerged ? 1 : 0,
                            noise.valid ? 1 : 0, noise.a, noise.b, noise.levelScale, rendered.lensShading.valid() ? 1 : 0,
                            rendered.width, rendered.height, noise.a > 0.0f ? noise.b / noise.a : 0.0f, noise.bMax,
                            noise.valid && noise.bMax > 0.0f && noise.b >= 0.999f * noise.bMax * noise.a ? 1 : 0,
                            rendered.chromaNoiseCeiling);
    }
}
// RawTherapee capture sharpening on the demosaiced pre-WB image, in place,
// before post-demosaic (RT's order: before denoise and white balance). The
// deconvolution runs in bands of tile rows with a submission between them so
// the viewfinder keeps the GPU; a last submission bounds the stage and makes
// the GPU-chosen radius/contrast readable for the log.
constexpr uint32_t kCaptureSharpenBandRows = 16;
// Experimental fine-detail stage in the same slot (capture_sharpening/FineDetail.h). Its noise gate needs this image's
// noise before anything changes it: the chroma denoise's tile statistics are recorded and fitted first (one short
// submission), with the lens-shading map the image carries. Without a usable model the stage is skipped (the noise
// gate is what keeps it off flat areas). The image barrier is the caller's.
void recordFineDetail(RenderResources& resources, RenderCommandSession& commands, const RenderedStillContext& rendered,
                      VkImage sourceImage, VkImageView sourceView, const RenderResources::Diagnostic& emit) {
    const auto begin = std::chrono::steady_clock::now();
    resources.ensureFineDetail();
    const auto shading = rendered.lensShading.view();
    const bool merged = rendered.mergedInput || rendered.chromaMerged;
    resources.noiseProbe().record(commands.command(), sourceView, rendered.width, rendered.height);
    commands.submitAndRestart("fine-detail-noise");
    const raw_denoise::NoiseEstimate noise = resources.noiseProbe().fit(shading, merged);
    const float strength = develop::captureSharpenFineDetailStrength(rendered.captureSharpenIterations);
    bool recorded = false;
    auto& fine = resources.fineDetail();
    if (noise.valid) {
        rawr::capsharp::FineDetailInfo info{};
        info.commandBuffer = commands.command();
        info.width = rendered.width;
        info.height = rendered.height;
        info.image = sourceImage;
        info.view = sourceView;
        for (int c = 0; c < 3; ++c) info.whiteBalance[c] = rendered.whiteBalanceRgb[c];
        info.strength = strength;
        info.noiseA = noise.a;
        info.noiseB = noise.b;
        if (shading.valid()) {
            info.shading.gains = shading.gains;
            info.shading.width = shading.width;
            info.shading.height = shading.height;
        }
        recorded = fine.record(info);
        if (recorded) commands.submitAndRestart("capture-sharpen");
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    const auto g4 = [](float v) {
        char text[32];
        std::snprintf(text, sizeof text, "%.4g", double(v));
        return std::string(text);
    };
    // Logged directly: capture-side renderers run without a diagnostic sink.
    const std::string line = "CAPTURE_SHARPENING requestId=" + std::to_string(rendered.requestId) +
         " method=fine_detail strength=" + g4(strength) + " recorded=" + (recorded ? "1" : "0") +
         " noiseValid=" + (noise.valid ? "1" : "0") + " noiseA=" + g4(noise.a) +
         " noiseB=" + g4(noise.b) + " merged=" + (merged ? "1" : "0") +
         " shading=" + (shading.valid() ? "1" : "0") + " strips=" + std::to_string(fine.lastStripCount()) +
         " dims=" + std::to_string(rendered.width) + "x" + std::to_string(rendered.height) +
         " scratchBytes=" + std::to_string(fine.scratchBytes()) + " wallMs=" + std::to_string(ms);
    __android_log_print(ANDROID_LOG_INFO, "RawrCamNative", "%s", line.c_str());
    emit(line);
}
void recordCaptureSharpening(RenderResources& resources, RenderCommandSession& commands,
                             const RenderedStillContext& rendered, VkImage sourceImage, VkImageView sourceView,
                             VkImageView clipStateView, const RenderResources::Diagnostic& emit) {
    if (rendered.captureSharpenIterations == 0) {
        __android_log_print(ANDROID_LOG_INFO, "RawrCamNative", "CAPTURE_SHARPENING requestId=%llu iterations=0",
                            static_cast<unsigned long long>(rendered.requestId));
        return;
    }
    resources.ensureCaptureSharpening();
    auto& sharpening = resources.captureSharpening();
    VkImageMemoryBarrier written{};
    written.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    written.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    written.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    written.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    written.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    written.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    written.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    written.image = sourceImage;
    written.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(commands.command(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &written);
    if (rendered.captureSharpenFineDetail) {
        recordFineDetail(resources, commands, rendered, sourceImage, sourceView, emit);
        return;
    }
    rawr::capsharp::RecordInfo info{};
    info.commandBuffer = commands.command();
    info.width = rendered.width;
    info.height = rendered.height;
    info.image = sourceImage;
    info.view = sourceView;
    info.clipState = clipStateView;
    info.cfaPattern = rendered.cfaPattern;
    for (int c = 0; c < 3; ++c) info.whiteBalance[c] = rendered.whiteBalanceRgb[c];
    info.params.iterations = rendered.captureSharpenIterations;
    info.deconvBandRows = kCaptureSharpenBandRows;
    const auto begin = std::chrono::steady_clock::now();
    sharpening.setTileBoundary([&] { commands.submitAndRestart("capture-sharpen"); });
    bool recorded = false;
    try {
        recorded = sharpening.record(info);
    } catch (...) {
        sharpening.setTileBoundary({});
        throw;
    }
    sharpening.setTileBoundary({});
    if (recorded) commands.submitAndRestart("capture-sharpen");
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    const auto result = sharpening.lastResult();
    // Logged directly: capture-side renderers run without a diagnostic sink.
    const std::string line = "CAPTURE_SHARPENING requestId=" + std::to_string(rendered.requestId) +
         " iterations=" + std::to_string(rendered.captureSharpenIterations) + " recorded=" + (recorded ? "1" : "0") +
         " radius=" + std::to_string(result.radius) + " contrast=" + std::to_string(result.contrast) +
         " strips=" + std::to_string(sharpening.lastStripCount()) + " clip=" + (clipStateView ? "sensor" : "derived") +
         " dims=" + std::to_string(rendered.width) + "x" + std::to_string(rendered.height) +
         " scratchBytes=" + std::to_string(sharpening.scratchBytes()) + " wallMs=" + std::to_string(ms);
    __android_log_print(ANDROID_LOG_INFO, "RawrCamNative", "%s", line.c_str());
    emit(line);
}
void closeSpareTimings(RenderCommandSession& commands, bool lookStageTimed) {
    // Timing slots 12-15 have no stage owner: close them as adjacent 0ms
    // pairs so the fixed 0-16 fetch never wedges on unwritten queries.
    if (!commands.timingPool()) return;
    // With the look engine slots 12-13 time its Local tone + Dehaze stage instead.
    for (uint32_t i : {12u, 13u, 14u, 15u}) {
        if (lookStageTimed && i < 14u) continue;
        vkCmdWriteTimestamp(commands.command(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, commands.timingPool(), i);
    }
}
// Local tone mapping (exposure fusion): a regional gain applied in
// place to the scene-linear images every later stage reads (tone/film read
// the SDR image, the gain map's HDR tap the post-demosaic output), measured
// as rendered (AE post-gain x render exposure). Inside the non-reuse block:
// a reused linear result already carries it.
void recordLocalTone(RenderResources& resources, RenderCommandSession& commands, const RenderedStillContext& rendered,
                     const RenderResources::Diagnostic& emit) {
    const auto& lt = rendered.tonemapParams.localTone;
    if (!rawr::local_tone::fusionActive(lt.shadowsEv)) return;
    resources.ensureLocalTone();
    // Earlier stages (post-demosaic) wrote these images in place.
    VkMemoryBarrier written{};
    written.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    written.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    written.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(commands.command(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
                         1, &written, 0, nullptr, 0, nullptr);
    rawr::local_tone::FusionRecordInfo info{};
    info.commandBuffer = commands.command();
    info.width = rendered.width;
    info.height = rendered.height;
    const VkImage hdr = resources.postDemosaic().outputImage(), sdr = resources.postDemosaic().sdrOutputImage();
    info.measure = {hdr, resources.postDemosaic().outputView()};
    info.targets[0] = info.measure;
    info.targetCount = 1;
    if (sdr != VK_NULL_HANDLE && sdr != hdr) {
        info.targets[1] = {sdr, resources.postDemosaic().sdrOutputView()};
        info.targetCount = 2;
    }
    info.cameraToWorking = rendered.cameraToWorkingColumnMajor;
    info.renderGain = rendered.tonemapParams.aePostGain * std::exp2(rendered.tonemapParams.exposureEV);
    info.params = rawr::local_tone::fusionParams(lt.shadowsEv, lt.highlightsEv, lt.sigma, lt.coarsestMip, lt.boostLocalContrast != 0,
                                                   lt.shadowDetail);
    const bool recorded = resources.localTone().record(info);
    emit("LOCAL_TONE requestId=" + std::to_string(rendered.requestId) + " shadowsEv=" + std::to_string(lt.shadowsEv) +
         " highlightsEv=" + std::to_string(lt.highlightsEv) + " targets=" + std::to_string(info.targetCount) +
         " recorded=" + (recorded ? "1" : "0"));
}

// Look engine: the look's Dynamic Range stage (dehaze + local Laplacian) in fusion's place, on the same images
// (the gain map's HDR tap and the SDR copy tone/film read), from the capture's own look (recipe "lookControls"),
// so a re-develop renders the same. Two submissions: the statistics are read on the host to plan the filter.
void recordDynamicRange(RenderResources& resources, RenderCommandSession& commands,
                        const RenderedStillContext& rendered, const RenderResources::Diagnostic& emit) {
    if (!rendered.look) return;
    const auto dr = tonemap_integration::decodeDynamicRange(*rendered.look);
    if (!dr.active()) return;
    const auto begin = std::chrono::steady_clock::now();
    resources.ensureDynamicRange();
    DynamicRangeTargets targets{};
    targets.width = rendered.width;
    targets.height = rendered.height;
    const VkImage hdr = resources.postDemosaic().outputImage(), sdr = resources.postDemosaic().sdrOutputImage();
    targets.first = {hdr, resources.postDemosaic().outputView()};
    if (sdr != VK_NULL_HANDLE && sdr != hdr) targets.second = {sdr, resources.postDemosaic().sdrOutputView()};
    const auto luma = dynamicRangeLuma(rendered.cameraToWorkingColumnMajor,
                                       rendered.tonemapParams.aePostGain * std::exp2(rendered.tonemapParams.exposureEV));
    auto& stage = resources.dynamicRange();
    const auto r = stage.recordStill(
        commands.command(),
        [&] {
            commands.submitAndRestart("dynamic-range");
            return commands.command();
        },
        targets, luma, dr);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    emit("DYNAMIC_RANGE requestId=" + std::to_string(rendered.requestId) + " target=" + std::to_string(dr.target) +
         " shadows=" + std::to_string(dr.shadows) + " highlights=" + std::to_string(dr.highlights) +
         " detail=" + std::to_string(dr.detail) + " dehaze=" + std::to_string(dr.dehazeStrength) +
         " distance=" + std::to_string(dr.dehazeDistance) + " lo=" + std::to_string(r.stats.lo) +
         " hi=" + std::to_string(r.stats.hi) + " baseRange=" + std::to_string(r.stats.baseRange) +
         " beta=" + std::to_string(r.plan.beta) + " anchors=" + std::to_string(r.plan.anchors) +
         " targets=" + (targets.second.view ? "2" : "1") + " dehazed=" + (r.dehaze ? "1" : "0") +
          " recorded=" + (r.applied ? "1" : "0") + " identity=" + (r.identity ? "1" : "0") + " scratchBytes=" + std::to_string(stage.deviceBytes()) +
         " dims=" + std::to_string(rendered.width) + "x" + std::to_string(rendered.height) +
         " wallMs=" + std::to_string(ms));
}

struct GainmapRecording {
    bool clipUsed;
    float clipBoost;
};
GainmapRecording recordGainmapAndReadback(RenderResources& resources, RenderCommandSession& commands,
                                          const RenderedStillContext& rendered, VkImage clipStateImage,
                                          VkImageView clipStateView, bool filmUsedGlow,
                                          const std::optional<tonemap::TonemapRecordInfo>& deferredLookLut,
                                          const RenderResources::Diagnostic& emit) {
    // Cached for the GPU-timing log below (gri dies with its block).
    bool gainmapClipUsed = false;
    float gainmapClipBoost = 0.0f;
    if (rendered.ultraHdrEnabled) {
        VkImageMemoryBarrier mapInit{};
        mapInit.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        mapInit.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        mapInit.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        mapInit.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        mapInit.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        mapInit.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        mapInit.image = resources.map().image;
        mapInit.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageMemoryBarrier sdrRead{};
        sdrRead.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        sdrRead.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        sdrRead.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        sdrRead.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        sdrRead.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        sdrRead.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        sdrRead.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        sdrRead.image = resources.output().image;
        sdrRead.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageMemoryBarrier preGain[2] = {mapInit, sdrRead};
        vkCmdPipelineBarrier(commands.command(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 2, preGain);
        if (filmUsedGlow) {
            // Film wrote the glow quotient above (SHADER_WRITE):
            // GENERAL->GENERAL read-after-write for the gain-map read.
            VkImageMemoryBarrier glowRead{};
            glowRead.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            glowRead.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            glowRead.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            glowRead.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
            glowRead.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            glowRead.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            glowRead.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            glowRead.image = resources.glow().image;
            glowRead.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(commands.command(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &glowRead);
        }
        if (commands.timingPool())
            vkCmdWriteTimestamp(commands.command(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, commands.timingPool(), 8);
        // The clip mask (when the caller supplied one) may have been
        // written by the highlight/derive stages earlier in this same
        // command buffer: GENERAL->GENERAL read-after-write barrier.
        // Contract: half-res R16UI on the map grid (all producers
        // honor this; MFS ceil-vs-floor can oversize by 1px, never
        // undersize, so gid indexing stays in bounds).
        gainmap::GainmapRecordInfo gri{};
        gri.commandBuffer = commands.command();
        // The HDR tap is always the scene-linear post-demosaic image
        // (white-balanced camera RGB); film glow rides as a separate
        // quotient input so the tap needs no per-stock scale.
        gri.hdr = {resources.postDemosaic().outputView(), VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_LAYOUT_GENERAL,
                   rendered.width, rendered.height};
        if (filmUsedGlow) {
            gri.glow = {resources.glow().view, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_LAYOUT_GENERAL, rendered.width,
                        rendered.height};
        }
        gri.sdr = {resources.output().view, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_LAYOUT_GENERAL, rendered.width,
                   rendered.height};
        gri.map = {resources.map().view, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_LAYOUT_GENERAL,
                   resources.outputView().gainmapWidth, resources.outputView().gainmapHeight};
        // The sensor clip mask doesn't follow a mirrored HDR tap.
        if (clipStateView != VK_NULL_HANDLE && clipStateImage != VK_NULL_HANDLE && rendered.lensMirror == 0u) {
            VkImageMemoryBarrier clipRead{};
            clipRead.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            clipRead.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
            clipRead.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            clipRead.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
            clipRead.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            clipRead.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            clipRead.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            clipRead.image = clipStateImage;
            clipRead.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(commands.command(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &clipRead);
            gri.clip = {clipStateView, VK_FORMAT_R16_UINT, VK_IMAGE_LAYOUT_GENERAL, resources.outputView().gainmapWidth,
                        resources.outputView().gainmapHeight};
        }
        // Cached for the GPU-timing log below (gri dies with its block).
        gri.params = rendered.gainmapParams;
        gri.params.writeHdrChromaticity =
            resources.gainmapStorageHeight() == 2u * resources.outputView().gainmapHeight;
        // The SDR base carries the adaptive tone lift (tonemap or film
        // exposure stage); give the HDR tap the same luminance gain. Both
        // stages evaluate the curve at Y * aePostGain of the unexposed input.
        const auto& adaptive = rendered.tonemapParams.adaptiveTone;
        if (rendered.filmEnabled || rendered.tonemapParams.renderTransform != tonemap::RenderTransform::Log) {
            gri.params.adaptiveTone[0] = adaptive.liftEv;
            gri.params.adaptiveTone[1] = adaptive.keyEv;
            gri.params.adaptiveTone[2] = adaptive.highlightEv;
            gri.params.adaptiveToneLumaScale = rendered.tonemapParams.aePostGain / gri.params.hdrExposure;
        }
        // The SDR base also carries the Grade sliders (before the render);
        // grade the tap the same way so HDR displays keep them (Highlights-
        // would otherwise be undone). The engine knows its grade space.
        if (!rendered.filmEnabled) {
            if (const auto block = resources.tone().gradeTapBlock(rendered.tonemapParams)) {
                gri.params.gradeTapBlock = *block;
                gri.params.gradeTap = true;
            }
        }
        gainmapClipUsed = gri.clip.view != VK_NULL_HANDLE;
        gainmapClipBoost = gri.params.clipBoost;
        // HDR pixels are camera RGB: the calibrated matrix wins over
        // the AP1->sRGB default baked into GainmapParams. The glow
        // quotient needs no matrix (dimensionless post/pre ratio).
        if (rendered.hasGainmapCst) {
            std::memcpy(gri.params.hdrToLinearSrgbRowMajor, rendered.gainmapCstRowMajor.data(),
                        sizeof(gri.params.hdrToLinearSrgbRowMajor));
        }
        // AgX: render the exposed tap through AgX for the map's display
        // ceiling, so HDR highlights follow AgX's hue path and desaturate
        // less with more headroom instead of reverting to raw scene color.
        if (!rendered.filmEnabled && rawrcam::tonemap_integration::isAgxProfile(rendered.colorRenderProfile)) {
            const float headroom = std::exp2(rawrcam::color::UltraHdrParams{}.gainMapDisplayCap);
            // The look engine's look runs in front of AgX, as in the SDR render, so the tap enters AgX from the look's
            // linear space (Display P3 or sRGB, moved there below); without a look it enters from camera colour.
            const bool lookInFront = resources.lookTable() && resources.lookStage();
            const bool p3Tap = rendered.tonemapParams.outputSpace.gamut == tonemap::color::Gamut::DisplayP3;
            const auto toBase = tonemap::color::linearGamutMatrix(
                lookInFront && p3Tap ? tonemap::color::Gamut::DisplayP3 : tonemap::color::Gamut::SRgbRec709,
                tonemap::color::Gamut::Rec2020);
            tonemap::color::Mat3 inputToBase{};
            if (lookInFront) {
                inputToBase = toBase;
            } else {
                for (int r = 0; r < 3; ++r)
                    for (int c = 0; c < 3; ++c)
                        for (int k = 0; k < 3; ++k)
                            inputToBase[r * 3 + c] += toBase[r * 3 + k] * gri.params.hdrToLinearSrgbRowMajor[k * 3 + c];
            }
            const auto block =
                tonemap::packAgxGpuBlock(tonemap::agxForHeadroom(rendered.tonemapParams.agx, headroom), inputToBase,
                                         headroom, rendered.tonemapParams.outputSpace.gamut);
            static_assert(sizeof(block) == sizeof(gri.params.agxTapBlock));
            std::memcpy(gri.params.agxTapBlock.data(), &block, sizeof(block));
            gri.params.agxTap = true;
            emit("STILL_GAINMAP_HDR_TAP tap=agx headroom=" + std::to_string(headroom));
        }
        // Display P3 base: the SDR luminance is read in P3 coordinates, so bring the HDR tap there too (an AgX tap with
        // no look in front renders into P3 through its block; with a look it needs the P3 tap like the others).
        const bool agxTapOwnsSpace = gri.params.agxTap && !(resources.lookTable() && resources.lookStage());
        if (rendered.tonemapParams.outputSpace.gamut == tonemap::color::Gamut::DisplayP3 && !agxTapOwnsSpace) {
            const auto toP3 = tonemap::color::linearGamutMatrix(tonemap::color::Gamut::SRgbRec709,
                                                                tonemap::color::Gamut::DisplayP3);
            float composed[9]{};
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 3; ++c)
                    for (int k = 0; k < 3; ++k) composed[r * 3 + c] += toP3[r * 3 + k] * gri.params.hdrToLinearSrgbRowMajor[k * 3 + c];
            std::memcpy(gri.params.hdrToLinearSrgbRowMajor, composed, sizeof(composed));
        }
        // Look engine: the SDR's look (after its grade, before the tonemap) goes on the HDR tap too, in the
        // tap's linear space (Display P3 when the block above moved it there, else linear sRGB).
        std::vector<float> lookTap;  // copied by record() below
        if (!rendered.filmEnabled && resources.lookTable() && resources.lookStage()) {
            const auto space = rendered.tonemapParams.outputSpace.gamut == tonemap::color::Gamut::DisplayP3
                                   ? tonemap::color::Gamut::DisplayP3
                                   : tonemap::color::Gamut::SRgbRec709;
            lookTap = tonemap::look::packLookTap(
                *resources.lookTable(), tonemap::color::linearGamutMatrix(space, tonemap::color::Gamut::DaVinciWideGamut),
                tonemap::color::linearGamutMatrix(tonemap::color::Gamut::DaVinciWideGamut, space));
            gri.params.lookTapData = lookTap.data();
            gri.params.lookTapFloats = lookTap.size();
            gri.params.lookStageData = resources.lookStage();
            static_assert(sizeof(tonemap::look::LookPixelStageGpu) == gainmap::GainmapParams::kLookStageBytes);
            gri.params.lookStageBytes = sizeof(tonemap::look::LookPixelStageGpu);
            emit("STILL_GAINMAP_HDR_TAP tap=look table=" + std::to_string(resources.lookTable()->size) +
                 " stage=" + (resources.lookStage()->flags[0] != 0u ? "1" : "0"));
        }
        // Sigmoid, filmic rgb, Custom curve and Profile curve: the tap goes through that tonemap rendered for the
        // display headroom (white raised, tonemap/look/LookTonemap.h), so the map carries its highlight range.
        std::vector<std::byte> tonemapTap;  // copied by record() below
        if (!lookTap.empty() && rendered.look) {
            const auto settings = rawrcam::tonemap_integration::decodeLook(*rendered.effectiveLook()).tonemapper;
            if (settings.kind != tonemap::look::Tonemapper::None) {
                const float headroom = std::exp2(rawrcam::color::UltraHdrParams{}.gainMapDisplayCap);
                static_assert(tonemap::look::kTonemapperGpuBytes == gainmap::GainmapParams::kTonemapTapBytes);
                tonemapTap = tonemap::look::packTonemapperHdr(settings, headroom);
                gri.params.tonemapTapData = tonemapTap.data();
                gri.params.tonemapTapBytes = tonemapTap.size();
                gri.params.tonemapTapDisplayP3 =
                    rendered.tonemapParams.outputSpace.gamut == tonemap::color::Gamut::DisplayP3;
                emit("STILL_GAINMAP_HDR_TAP tap=tonemap kind=" + std::to_string(static_cast<int>(settings.kind)) +
                     " headroom=" + std::to_string(headroom));
            }
        }
        if (filmUsedGlow) {
            emit("STILL_GAINMAP_HDR_TAP tap=film_glow_gain");
            __android_log_print(ANDROID_LOG_INFO, "RawrCamNative",
                                "STILL_GAINMAP_HDR_TAP tap=film_glow_gain requestId=%llu",
                                (unsigned long long)rendered.requestId);
        }
        resources.gainmap().record(gri);
        if (deferredLookLut) {
            // The gain map has read the picture before the Look LUT; now put the Look LUT on it (the base JPEG
            // and the fit stage below see the finished picture). The gain map's reads finish first (write after
            // read), and its writes are visible to the stage below.
            VkMemoryBarrier lutOrder{};
            lutOrder.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            lutOrder.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            lutOrder.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            vkCmdPipelineBarrier(commands.command(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &lutOrder, 0, nullptr, 0, nullptr);
            tonemap::TonemapRecordInfo finalTone = *deferredLookLut;
            finalTone.commandBuffer = commands.command();
            finalTone.skipLookLut = false;
            resources.tone().record(finalTone);
            vkCmdPipelineBarrier(commands.command(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &lutOrder, 0, nullptr, 0, nullptr);
            emit("STILL_GAINMAP_ORDER ratio=before_look_lut");
        }
        if (commands.timingPool())
            vkCmdWriteTimestamp(commands.command(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, commands.timingPool(), 18);
        if (auto* fit = resources.gainMapFit())
            fit->record(commands.command(), resources.map().view, resources.output().view, rendered.width,
                        rendered.height, gri.params.writeHdrChromaticity, *rendered.gainMapFitParams);
        if (commands.timingPool()) {
            vkCmdWriteTimestamp(commands.command(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, commands.timingPool(), 19);
            vkCmdWriteTimestamp(commands.command(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, commands.timingPool(), 9);
        }
    } else if (commands.timingPool()) {
        // Keep every gain map query written so the timing fetch stays a
        // fixed read (0ms when gainmap is off).
        vkCmdWriteTimestamp(commands.command(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, commands.timingPool(), 8);
        vkCmdWriteTimestamp(commands.command(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, commands.timingPool(), 9);
        vkCmdWriteTimestamp(commands.command(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, commands.timingPool(), 18);
        vkCmdWriteTimestamp(commands.command(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, commands.timingPool(), 19);
    }

    VkImageMemoryBarrier copyBarrier{};
    copyBarrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    // Film path's last writer is the upscale blit (transfer); tonemap
    // path's is the shader. Cover both.
    copyBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    copyBarrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    copyBarrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    copyBarrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    copyBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    copyBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    copyBarrier.image = resources.output().image;
    copyBarrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(commands.command(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &copyBarrier);
    // Development inputs ride along so a black still can be told apart from black RAW in device logs.
    const auto& cam = rendered.cameraToWorkingColumnMajor;
    __android_log_print(ANDROID_LOG_INFO, "RawrCamNative",
                        "STILL_RENDER_RECORDED requestId=%llu ultraHdr=%d dims=%ux%u cfa=%u film=%d "
                        "wbRgb=[%.4f,%.4f,%.4f] exposureEV=%.3f aePostGain=%.4f "
                        "camToWorkingColMajor=[%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f]",
                        (unsigned long long)rendered.requestId, rendered.ultraHdrEnabled ? 1 : 0, rendered.width,
                        rendered.height, rendered.cfaPattern, rendered.filmEnabled ? 1 : 0, rendered.whiteBalanceRgb[0],
                        rendered.whiteBalanceRgb[1], rendered.whiteBalanceRgb[2], rendered.tonemapParams.exposureEV,
                        rendered.tonemapParams.aePostGain, cam[0], cam[1], cam[2], cam[3], cam[4], cam[5], cam[6],
                        cam[7], cam[8]);
    VkBufferImageCopy bic{};
    bic.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    bic.imageExtent = {rendered.width, rendered.height, 1};
    vkCmdCopyImageToBuffer(commands.command(), resources.output().image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           resources.readbackBuffer(), 1, &bic);
    if (rendered.postDemosaicReadbackEnabled && resources.postDemosaicReadbackBuffer() != VK_NULL_HANDLE) {
        const VkImage postImg = resources.postDemosaic().outputImage();
        VkImageMemoryBarrier postToSrc{};
        postToSrc.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        postToSrc.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        postToSrc.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        postToSrc.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        postToSrc.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        postToSrc.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        postToSrc.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        postToSrc.image = postImg;
        postToSrc.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(commands.command(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &postToSrc);
        VkBufferImageCopy pbc{};
        pbc.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        pbc.imageExtent = {rendered.width, rendered.height, 1};
        vkCmdCopyImageToBuffer(commands.command(), postImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               resources.postDemosaicReadbackBuffer(), 1, &pbc);
        postToSrc.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        postToSrc.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        postToSrc.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        postToSrc.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        vkCmdPipelineBarrier(commands.command(), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &postToSrc);
    }
    if (rendered.ultraHdrEnabled) {
        VkImageMemoryBarrier mapCopy{};
        mapCopy.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        mapCopy.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        mapCopy.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        mapCopy.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        mapCopy.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        mapCopy.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        mapCopy.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        mapCopy.image = resources.map().image;
        mapCopy.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(commands.command(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &mapCopy);
        VkBufferImageCopy mbc{};
        mbc.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        // With a fitted map the JPEG needs only the first plane. The optional
        // second plane contains the scene chromaticity already applied on GPU.
        const auto view = resources.outputView();
        mbc.imageExtent = {view.gainmapWidth, resources.gainMapFit() ? view.gainmapHeight : resources.gainmapStorageHeight(), 1};
        vkCmdCopyImageToBuffer(commands.command(), resources.map().image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               resources.gainmapReadbackBuffer(), 1, &mbc);
    }

    VkMemoryBarrier hostRead{};
    hostRead.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    hostRead.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    hostRead.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(commands.command(), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &hostRead, 0, nullptr, 0, nullptr);
    return {gainmapClipUsed, gainmapClipBoost};
}
}  // namespace
RenderedStillCompletion executeStillRender(RenderResources& resources, RenderCommandSession& commands,
                                           const RenderDeviceContext& device, const RenderedStillContext& rendered,
                                           VkImage sourceImage, VkImageView sourceView, VkImage clipStateImage,
                                           VkImageView clipStateView, const std::string& filesDir,
                                           const RenderResources::Diagnostic& emit) {
    RenderedStillCompletion done{};
    done.requestId = rendered.requestId;
    done.width = rendered.width;
    done.height = rendered.height;
    {
        done.highlightStage =
            !rendered.highlightReconstructionEnabled ? 0 : (rendered.highlightReconstructionMethod == 1u ? 2 : 1);
        done.defringeEnabled = std::isfinite(rendered.defringeStrength) && rendered.defringeStrength > 0.0f;
    }
    done.presentationQuarterTurns = rendered.presentationQuarterTurns;
    const auto t0 = std::chrono::steady_clock::now();
    try {
        done.engineBuildMs = resources.prepareEngines(rendered);
        const bool hasSensorClipState = clipStateView != VK_NULL_HANDLE;
        // Clip provenance: single-frame stills carry sensor CFA evidence
        // from SharedHighlightRuntime; multiframe carries the prepareRgb
        // mask (merged-derived, optionally ORed with reference sensor bits
        // via 1A). A null view falls back to PostDemosaicProcessor's
        // conservative pre-WB RGB derive.
        const char* clipEvidence = !hasSensorClipState                      ? "derived_normalized_rgb"
                                   : rendered.multiframeSensorClipOrApplied ? "multiframe_sensor_or"
                                   : rendered.clipFromMultiframe            ? "multiframe_derived_rgb"
                                                                            : "sensor_cfa";
        emit(std::string("STILL_HIGHLIGHT_RECOVERY_CONFIGURED mode=") +
             (rendered.highlightReconstructionMethod == 1u ? "coloropp" : "guided_channel_fit") +
             " requested=" + (rendered.highlightReconstructionEnabled ? "true" : "false") +
             " enabled=" + (rendered.highlightReconstructionEnabled ? "true" : "false") + " evidence=" + clipEvidence +
             " domain=" + (rendered.highlightReconstructionMethod == 1u ? "pre_wb_camera_rgb" : "post_wb_camera_rgb") +
             " requestId=" + std::to_string(rendered.requestId) + " steps=" + std::to_string(rendered.fccSteps) +
             " threshold=" + std::to_string(rendered.highlightThreshold) +
             " compression=" + std::to_string(rendered.highlightCompression) +
             " defringe=" + std::to_string(done.defringeEnabled ? std::min(rendered.defringeStrength, 1.0f) : 0.0f) +
             " fccBytes=" + std::to_string(resources.postDemosaic().fccAllocatedBytes()) +
             " defringeBytes=" + std::to_string(resources.postDemosaic().defringeAllocatedBytes()));

        const bool preWbOk = !rendered.diagnosticsEnabled ||
                             dumpRenderImage(device, sourceImage, rendered.width, rendered.height,
                                             filesDir + "/rawrcam_diag_pre_wb_latest.rgba16f", rendered.diagnosticRoi);

        commands.create(device);
        commands.begin();
        double sharpenWaitMs = 0.0;
        if (!rendered.reuseLinearResult) {
            const auto sharpenBegin = std::chrono::steady_clock::now();
            const auto waitBefore = commands.chunkWaitMs();
            recordCaptureSharpening(resources, commands, rendered, sourceImage, sourceView, clipStateView, emit);
            if (rendered.captureSharpenIterations > 0) {
                done.captureSharpenMs = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - sharpenBegin).count();
                sharpenWaitMs = commands.chunkWaitMs() - waitBefore;
            }
            recordPostDemosaic(resources, commands, rendered, sourceImage, sourceView, clipStateImage, clipStateView);
            if (rendered.dcpProfile) {
                resources.dcpStage().record(commands.command(), rendered.dcpProfile, rendered.sensorToLinearSrgb,
                    rendered.dcpWeight1, rendered.width, rendered.height,
                    resources.postDemosaic().outputView(), resources.postDemosaic().sdrOutputView(),
                    !resources.lookEngine());
            }
            closeSpareTimings(commands, resources.lookEngine());
            // The look engine replaces exposure fusion with the look's Dynamic Range stage.
            if (resources.lookEngine()) {
                if (commands.timingPool())
                    vkCmdWriteTimestamp(commands.command(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, commands.timingPool(), 12);
                recordDynamicRange(resources, commands, rendered, emit);
                if (toneAfterDynamicRange(resources, rendered) && !sdrToneTapUnused(rendered))
                    resources.postDemosaic().recordDeferredColoroppTone(
                        commands.command(), rendered.highlightCompression, highlightToneGain(rendered));
                if (commands.timingPool())
                    vkCmdWriteTimestamp(commands.command(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, commands.timingPool(), 13);
            } else
                recordLocalTone(resources, commands, rendered, emit);
        } else if (commands.timingPool()) {
            // Skipped stages still own valid adjacent zero-duration timestamp pairs.
            for (uint32_t i : {0u,1u,2u,3u,4u,5u,10u,11u,12u,13u,14u,15u,16u,17u,18u,19u})
                vkCmdWriteTimestamp(commands.command(), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, commands.timingPool(), i);
        }
        // Every post-demosaic submission has completed (each chunk waits on its
        // fence), and the commands recorded since read only its outputs. Free
        // its spare full-size images before the RGBA8 output, readback and gain
        // map exist, so the two sets never peak together. Only for large frames:
        // on the V2562 the allocation right after the free costs ~10-15 ms at
        // 12 MP (a wash against the memory saved) but the peak matters at 50 MP.
        constexpr std::uint64_t kReleaseScratchMinPixels = 20'000'000;
        if (!rendered.reuseLinearResult && !resources.enginePersistenceEnabled() &&
            static_cast<std::uint64_t>(rendered.width) * rendered.height >= kReleaseScratchMinPixels)
            resources.postDemosaic().releaseScratch();
        resources.createPixels(rendered);

        VkImageMemoryBarrier dst{};
        dst.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        dst.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        dst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        dst.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        dst.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        dst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        dst.image = resources.output().image;
        dst.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(commands.command(), VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &dst);

        emit("STILL_RENDER_STAGE tone");
        const auto film = renderFilmOrTone(resources, commands, rendered, sourceView, filesDir, emit);
        done.filmRendered = film.rendered;
        done.filmFallbackMemory = film.memoryRejected;
        if (film.memoryRejected) throw std::runtime_error("film_memory_requires_dng");
        const bool filmUsedGlow = film.usedGlow;

        commands.submitAndRestart("tone");

        emit("STILL_RENDER_STAGE gainmap");
        const auto gainmap =
            recordGainmapAndReadback(resources, commands, rendered, clipStateImage, clipStateView, filmUsedGlow,
                                     film.deferredLookLut, emit);
        const auto tSubmit = std::chrono::steady_clock::now();
        commands.finish(rendered.requestId);
        __android_log_print(ANDROID_LOG_INFO, "RawrCamNative", "STILL_RENDER_FENCE_DONE requestId=%llu",
                            (unsigned long long)rendered.requestId);
        const auto tFence = std::chrono::steady_clock::now();
        resources.invalidateReadback();
        if (auto* fit = resources.gainMapFit())
            done.fittedGainMap = fit->result(resources.gainmapStorageHeight() != resources.outputView().gainmapHeight);
        // Setup is CPU-side only (resources, engines, recording); every
        // fence wait (intermediate chunks + final) covers the GPU
        // timestamp ranges plus scheduling and queue gaps, and the
        // residual below attributes exactly that remainder.
        done.renderSetupMs =
            std::max(0.0, std::chrono::duration<double, std::milli>(tSubmit - t0).count() - commands.chunkWaitMs()
                          - (done.captureSharpenMs - sharpenWaitMs));
        done.queueGapsMs = std::chrono::duration<double, std::milli>(tFence - tSubmit).count() + commands.chunkWaitMs()
                          - sharpenWaitMs;
        completeReadback(resources, commands, rendered, sourceImage, filesDir, preWbOk, clipEvidence,
                         gainmap.clipUsed, gainmap.clipBoost, tFence, done, emit);
        resources.releaseCompletedProcessing();
        done.success = true;

    } catch (const std::exception& e) {
        done.error = e.what();
        __android_log_print(ANDROID_LOG_ERROR, "RawrCamNative", "STILL_RENDER_FAIL requestId=%llu error=%s",
                            (unsigned long long)rendered.requestId, done.error.c_str());
        // A failed or timed-out wait can leave this render's submissions (chunks,
        // film tiles) running. Callers free the command pool, engines and
        // images next, so the queue must drain first. Device loss also returns here.
        std::lock_guard<std::mutex> queueLock(*device.queueSubmitMutex);
        const VkResult idle = vkQueueWaitIdle(device.queue);
        if (idle != VK_SUCCESS)
            __android_log_print(ANDROID_LOG_ERROR, "RawrCamNative", "STILL_RENDER_DRAIN requestId=%llu result=%d",
                                (unsigned long long)rendered.requestId, static_cast<int>(idle));
    }
    done.totalMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return done;
}
}  // namespace rawrcam::develop::rendered
