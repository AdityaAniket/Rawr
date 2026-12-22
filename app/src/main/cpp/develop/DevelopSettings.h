#pragma once
#include <cstdint>
#include <optional>
#include <string>

#include "tonemap/LookSpec.h"

#include "tonemap/ColorRenderProfile.h"
namespace rawrcam::develop {
enum class DemosaicAlgorithm : std::uint8_t { Rcd = 0, Vng4 = 2, DualRcdVng4 = 3, Amaze = 4, DualAmazeVng4 = 5 };
// Fine-detail capture sharpening strength for a capture sharpening level, given as its Richardson-Lucy iterations
// (Low 2, Medium 3, Sharp 4, Sharpest 6): 1 = the fitted curve.
inline float captureSharpenFineDetailStrength(std::uint32_t iterations) {
    return iterations >= 6 ? 1.3f : iterations >= 4 ? 1.0f : iterations >= 3 ? 0.75f : 0.5f;
}
// Persisted with the iterations in one word (capture journal): bit 31 = fine detail.
inline constexpr std::uint32_t kCaptureSharpenFineDetailBit = 0x80000000u;
struct DevelopSettings {
    bool pipelineDiagnosticsEnabled = false;
    rawrcam::tonemap_integration::ColorRenderProfile colorRenderProfile =
        rawrcam::tonemap_integration::ColorRenderProfile::RawrBase;
    std::string importedLutProfileId;
    // Settings > Experimental > Look Engine (recipe keys "lookEngine", "lookControls", "lookLut"); null: off.
    // See loadRenderTransformLut.
    std::optional<rawrcam::tonemap_integration::LookSpec> look;
    // Text for the JPEG / DNG description: what the look did (recipe "lookDescription"), and the part that still runs
    // when film replaces the tonemap and grade ("lookDescriptionFilm"). Empty: not described.
    std::string lookDescription;
    std::string lookDescriptionFilm;
    DemosaicAlgorithm demosaicAlgorithm = DemosaicAlgorithm::Amaze;
    bool dualAutoContrast = true;
    float dualContrastPercent = 20.0f;
    std::uint32_t fccSteps = 2;
    // Absolute chroma median + uniform reconstruction. Avoid chroma clipping
    // before the scene-linear highlight/tone stages.
    float fccEdgeSigma = 0.0f;
    float fccChromaBound = 0.0f;
    // Lab chroma repair after highlight reconstruction/FCC; strength 0 bypasses.
    // Legacy edge/luma fields remain for recipe compatibility only.
    float defringeStrength = 1.0f;
    float defringeEdgeThreshold = 0.02f;
    float defringeLumaFloor = 0.08f;
    // Profiled wavelet denoise (linear RGB, pre-WB). 0 disables
    // (legacy bit-identical); raw strength multiplier (validated 1..2, to 8).
    float denoiseStrength = 0.0f;
    // Shadow-preservation fulcrum (higher preserves more texture).
    float denoiseDetail = 1.0f;
    // Luma-band force (Y0 threshold scale, 0..1; shipped tuning 0.25) and
    // wavelet band count (1..7, shipped 7). Clamped at record time.
    float denoiseForceY = 0.25f;
    int denoiseMaxScale = 7;
    // Multiframe only: chroma-only profiled wavelet on the merge, noise from
    // the burst fit / frame count (independent of the single-frame denoise).
    bool multiframeChromaDenoise = false;
    // Rexture only: the JPEG renders from the merged RGB (LSC + clamp) instead of re-mosaicking it and running the
    // demosaic setting. Not stored in the burst journal: a capture restored from disk uses the standard path.
    bool multiframeNativeRgb = false;
    bool lensShadingCorrectionEnabled = false;
    bool highlightReconstructionEnabled = true;
    std::uint32_t highlightReconstructionMethod = 0;  // 0 propagation, 1 RawTherapee Coloropp
    float highlightThreshold = 1.0f;
    float highlightCompression = 45.0f;
    // RawTherapee capture sharpening right after demosaic: Richardson-Lucy
    // iterations (0 = off; the Image setting offers 3 / 5 / 10).
    std::uint32_t captureSharpenIterations = 0;
    // Experimental: the fine-detail stage (capture_sharpening/FineDetail.h) instead of Richardson-Lucy, at the
    // strength of the same level (captureSharpenFineDetailStrength).
    bool captureSharpenFineDetail = false;
    // Geometric undistort in the still WB pass (Camera2 LENS_DISTORTION model).
    // Default off; gated on full-pixel-array geometry + calibration upstream.
    bool distortionCorrectionEnabled = false;
};
}  // namespace rawrcam::develop
