#pragma once

#include <functional>
#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

#include "metadata/SourceFrames.h"
#include "color/UltraHdrParams.h"
#include "encoding/LensMetadata.h"
#include "encoding/OutputFd.h"
#include "metadata/GpsMetadata.h"
#include "metadata/LevelMetadata.h"
#include "metadata/AmbientMetadata.h"

namespace rawrcam::encoding::jpeg {

enum class ChromaSubsampling : std::uint8_t {
    Yuv444 = 0,
    Yuv422 = 1,
    Yuv420 = 2,
    Png444_16 = 3,
};

// Primaries the JPEG pixels are encoded in (transfer is always sRGB). Set only when the render really produced them.
enum class OutputGamut : std::uint8_t {
    SRgb = 0,
    DisplayP3 = 1,
};

// UltraHDR (JPEG_R) output intent. Disabled by default; the file stays a
// legacy SDR JPEG. When enabled, StillImageRenderer records a full-res
// recovery map on GPU (multi-channel RGB by default, preserving hue) and
// this writer dual-encodes + muxes (MPF + GContainer XMP + hdrgm +
// ISO 21496-1). Log2 fields mirror
// gainmap::GainmapParams; use toGainmapParams() so render and mux can never
// drift apart field-by-field.

struct JpegCaptureContext {
    // Owned destination; moves to JpegCaptureWriter, which closes it on every outcome.
    OutputFd outputFd;
    std::optional<rawrcam::color::GainMapFitResult> fittedGainMap;
    int deviceRotationDegrees = 0;
    std::int64_t wallClockUnixMillis = 0;
    std::int16_t utcOffsetMinutes = 0;
    std::string deviceMake;
    std::string deviceModel;
    std::string displayName;
    std::optional<tinydng_gps> gps;
    std::optional<rawrcam::metadata::CaptureLevel> level;
    std::optional<rawrcam::metadata::CaptureAmbient> ambient;
    std::optional<std::array<uint8_t, 4>> sourceExifVersion;
    int quality = 98;
    // Photo aspect ratio (num:den in sensor orientation, 0:0 = full frame): the writer
    // crops the JPEG (and its gain map) to it; the DNG is never cropped.
    std::uint32_t aspectNum = 0;
    std::uint32_t aspectDen = 0;
    // Rawr 17U fork: digital zoom at the shutter (camera/DigitalZoom.h); 1 = none. Cropped after the aspect, then
    // scaled back to the size the aspect left.
    float digitalZoom = 1.0f;
    float focal35Zoom = 1.0f;  // From Steve's Galaxy build: the digital zoom the EXIF 35 mm equivalent counts (set by the writer)
    // From Steve's Galaxy build: called with the enlarged picture (RGBA8, width x height), the picture it was enlarged from (one pixel
    // per pixel of the window) and that window in the pixels handed to the writer; may add detail in place
    // (capture/multiframe/ZoomDetail.h). Returns a line for the description, empty = none. Not journaled: it reads a live
    // burst.
    std::function<std::string(unsigned char* enlarged, std::uint32_t width, std::uint32_t height, const unsigned char* window,
                              std::uint32_t x, std::uint32_t y, std::uint32_t windowWidth, std::uint32_t windowHeight)>
        zoomDetail;
    ChromaSubsampling subsampling = ChromaSubsampling::Yuv420;
    // Requested by the app; the capture job resolves it (film/log renders stay sRGB) before rendering.
    OutputGamut outputGamut = OutputGamut::SRgb;
    rawrcam::color::UltraHdrParams ultraHdr;
    std::string rendererDisplayName;
    // Rawr 17U fork: the processing recipe JSON (CaptureRecipe.kt, or the Renderer's draft), written into the EXIF
    // MakerNote so the look can be read back from the JPEG (LookFiles.kt). Empty: none. Not journaled.
    std::string processingRecipe;
    // Processing provenance for EXIF; these values do not control development.
    bool appliedLensShadingCorrection = false;
    uint32_t appliedFccSteps = 1;
    // Frozen per-frame metadata filled after the same RAW snapshot used by DNG is captured.
    std::uint16_t exifOrientation = 1;
    std::int64_t exposureTimeNs = 0;
    std::int32_t sensitivity = 0;
    metadata::SourceFrames sourceFrames{};  // Rawr 17U fork: ASTRO / STAR TRAILS, the composite image fields
    // Flash (from apos-fandango's rawr-xiaomi14u) (Dec 5): EXIF Flash (0x9209): 1 fired, 0 not; unset when the camera didn't report it.
    std::optional<std::uint16_t> exifFlash;
    std::optional<float> aperture;
    std::optional<float> focalLengthMm;
    std::optional<std::array<std::uint32_t, 2>> digitalZoomRatio;
    // Transient capture-only input, copied from the pinned frame in the processing
    // lane. Lens strings/35mm equivalent are built later by the encoder worker.
    // Not journaled: recovery repopulates it from the persisted camera context.
    std::optional<std::array<float, 2>> captureSensorSizeMm;
    LensIdentityOptics captureLensOptics;
    std::int32_t captureLensFacing = -1;
    // Rawr 17U fork: the profile lens the frame came from ("1x ISZ", "Tele DCG"), for the lens as used in the EXIF.
    std::string captureLensId;
    // Re-rendered DNGs preserve source lens metadata instead of generating names.
    std::optional<std::uint16_t> focalLength35mm;
    std::optional<std::array<double, 4>> lensSpecification;
    std::optional<double> apertureValue;
    std::optional<double> maxApertureValue;
    std::string lensMake;
    std::string lensModel;
    std::string lensSerial;
    // Source capture time on re-renders; DateTime remains export time.
    bool preserveSourceTime = false;
    std::string dateTimeOriginal;  // "YYYY:MM:DD HH:MM:SS"
    std::string dateTimeDigitized;
    std::string offsetTimeOriginal;
    std::string subsecTimeOriginal;
    std::string offsetTimeDigitized;
    std::string subsecTimeDigitized;

    // Frozen public metadata. Keep implementation-specific algorithm names out of this report.
    std::string imageDescription;
    // Kotlin-built film block (stock/paper names + values), empty when film
    // was off at shutter time. Spliced into the description when the shot
    // rendered through film.
    std::string filmDescription;
    double demosaicMs = 0.0;
    double colorProcessingMs = 0.0;
    double highlightReconstructionMs = 0.0;
    double refinementMs = 0.0;
    double tonemapMs = 0.0;
    double lookStageMs = 0.0;  // look engine: Local tone + Dehaze
    double denoiseMs = 0.0;
    double gainmapMs = 0.0;
    // GPU gain map fit (timestamps 18->19); zero on the CPU or legacy path.
    double gainmapFitMs = 0.0;
    // Filled after rendering (not persisted): defringe + Inpaint Opposed tone
    // time, the effective highlight stage (-1 unknown, 0 off, 1 colour
    // propagation, 2 Inpaint Opposed) and whether defringe ran.
    double postTailMs = 0.0;
    double captureSharpenMs = 0.0;  // Wall time; excludes reused Renderer cache work.
    bool captureSharpenCached = false;
    int highlightStage = -1;
    bool defringeEnabled = false;
    double renderTotalMs = 0.0;
    // Wall-clock attribution of renderTotalMs so EXIF parts sum to the
    // total: pre-submit setup, submit→fence gaps beyond the GPU ranges,
    // post-fence readback + checksum.
    double renderSetupMs = 0.0;
    // Breakdown only (already inside demosaicMs / renderSetupMs).
    double demosaicSetupMs = 0.0;
    double renderEngineBuildMs = 0.0;
    double queueGapsMs = 0.0;
    double readbackMs = 0.0;
    // True when the shot rendered through film (tonemapMs then measures the
    // film record); EXIF labels the stage accordingly.
    bool filmRendered = false;
    // Reserved completion provenance. Memory fallback bypasses this writer
    // and emits the corresponding DNG-substitution outcome directly.
    bool filmFallbackMemory = false;

    // Multiframe TIMINGS assembly (writer-side). Set only by the multiframe
    // path; single-frame keeps the legacy block byte-identical. All stage
    // times in ms; multiframeTimingsBlock is preformatted in run().
    bool hasMultiframeTimings = false;
    std::string multiframeTimingsBlock;
    double multiframeTotalMs = 0.0;
    double mfBaseReadMs = 0.0;
    double mfProjectMs = 0.0;
    double mfRgbPrepMs = 0.0;
    bool mfDirectRgb = false;
    // Multiframe: when the capture was accepted (burst save and queue wait happen between this and the stages above).
    std::chrono::steady_clock::time_point acceptedAt{};
    // Multiframe: the shutter press on CLOCK_BOOTTIME (Android elapsedRealtimeNanos); 0 = unknown (e.g. a recovered
    // job). The capture itself (burst acquisition and journal writes) happens between this and acceptedAt.
    int64_t pressedAtBoottimeNs = 0;
};

}  // namespace rawrcam::encoding::jpeg
