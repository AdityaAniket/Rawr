#pragma once
#include <vulkan/vulkan.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "tonemap/TonemapMath.h"
#include "tonemap/Types.h"
#include "tonemap/Version.h"
#include "tonemap/look/LookPixelStage.h"
#include "tonemap/look/LookTonemap.h"
#include "tonemap/lut/LutChain.h"

namespace tonemap {

struct TonemapCreateInfo {
    VulkanContext context{};
    const uint32_t* shaderSpirv = nullptr;
    size_t shaderSpirvBytes = 0;
    // Must match the supplied shader variant. RGBA16F preserves encoded SDR
    // precision for a later GPU 10-bit YCbCr conversion. RGBA32F is available
    // for numerical validation before quantization.
    VkFormat outputFormat = VK_FORMAT_R8G8B8A8_UNORM;
    uint32_t workgroupSizeX = 8;
    uint32_t workgroupSizeY = 8;
    uint32_t maxFramesInFlight = 3;
    TonemapConfig config = TonemapPresets::NeutralBaseline().config;

    // Optional immutable user LUT configuration for this engine instance.
    // Iteration 2 keeps LUT resources creation-time immutable so no in-flight
    // descriptor/resource replacement can race preview frames. App-level LUT
    // switching is added in the next integration iteration.
    const lut::LutChain* lutChain = nullptr;
    // Buffer backend only (userLutTexture false) and lutChain required. Each
    // frame slot gets its own copy of the user LUT so updateUserLut() can swap
    // the texels without rebuilding the engine or stalling in-flight frames.
    bool updatableUserLut = false;
    // Look engine (tonemap/look/LookBake.h): non-null makes this a look-engine instance with these initial
    // per-pixel stage contents (shaders/look/look_stage.glsl); updateLookStage() swaps them. Needs the DWG / DI
    // render chain from look::bakeLookChain. Not for RAW video. Null: an ordinary engine, as before.
    // While the stage does not run (no colour limit in it, no colour equalizer) record() binds a pipeline without
    // the stage; with the stage on it binds the LOOK_STAGE variant (built on first use). With
    // look::kLookStageNoTable in the flags (look::packEngineStage: no colour balance or curves) it also binds a
    // LOOK_NO_TABLE variant that skips the look table (chain stage 0) and, for the scene-linear tonemaps and AgX,
    // every DaVinci Intermediate conversion; the chain still carries the baked table, which a later look with colour
    // balance uses again. A look engine has no tone sliders: record()
    // sends Contrast/Highlights/Shadows/Midtones/Whites/Blacks/Saturation/Vibrance as 0.
    const look::LookPixelStageGpu* lookStage = nullptr;
    // Look engine tonemap run per pixel after the look table (tonemap/look/LookTonemap.h; the chain is then the
    // look table, plus the Look LUT). Fixed per engine (a specialization constant); its data
    // (look::packTonemapper) can change with updateTonemapper(). Needs lookStage.
    look::Tonemapper tonemapper = look::Tonemapper::None;
    const std::vector<std::byte>* tonemapperData = nullptr;
    // Look engine: the chain's last stage is the Look LUT (look::bakeLookLut), applied on the final output.
    bool lookLut = false;
    // The video variant takes RAW_SENSOR directly and writes recording and
    // monitor outputs in one dispatch. The ordinary RGB API stays unchanged.
    bool rawVideoInput = false;
    // Linear-RGB video variant writes the same encoded (SDR or LOG) pixels to a separate
    // 8-bit monitor image while preserving RGBA16F for the encoder.
    bool videoMonitorOutput = false;
    // Must match RAWR_TONEMAP_NEUTRAL_TEXTURE in the supplied shader. Buffer
    // storage remains the default; callers select it when capability/timing
    // checks reject textures. Upload happens once at creation, never per frame.
    bool neutralLutTexture = false;
    // Must match RAWR_TONEMAP_USER_TEXTURE; includes all chain stages.
    bool userLutTexture = false;
    // With userLutTexture: store the chain as RGBA16F 3D textures sampled with
    // hardware trilinear filtering (must match RAWR_TONEMAP_USER_LINEAR).
    bool userLutLinear = false;
    // Required for textures. Caller externally synchronizes access to this
    // queue during creation; it must belong to lutUploadQueueFamily.
    VkQueue lutUploadQueue = VK_NULL_HANDLE;
    uint32_t lutUploadQueueFamily = 0;
    // record() binds a pipeline specialized to the render path its params
    // select, so the compiler drops the other paths (NTRL stills on Adreno 840
    // 10.6 -> 4.3 ms, same output). Each path's pipeline is built on its first
    // dispatch. Needs a shader built with RAWR_TONEMAP_RENDER_PATH=1. Off: one
    // generic pipeline, as before. RGB record() only; recordRaw() stays generic.
    bool specializeRenderPath = false;
};

struct TonemapRawFrame {
    VkImageView rawImageView = VK_NULL_HANDLE;
    VkBuffer rawBuffer = VK_NULL_HANDLE;
    uint32_t rawStridePixels = 0;
    uint32_t width = 0, height = 0, cfa = 0;
    float black[4]{};
    float white = 0.0f;
    float whiteBalance[4]{};
    const float* lensShading = nullptr;
    size_t lensShadingCount = 0;
    uint32_t lensShadingWidth = 0, lensShadingHeight = 0;
};

struct TonemapRecordInfo {
    VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    LinearRgbImageView input{};
    SrgbImageView output{};
    SrgbImageView monitor{};
    bool monitorEnabled = false;
    uint32_t frameSlot = 0;
    // Video monitor variants only: Inpaint Opposed SDR highlight compression
    // applied to the input (coloropp_tone.comp semantics, already mapped by
    // coloroppToneCompression/coloroppToneExposureGain). 0 disables it.
    float highlightCompression = 0.0f;
    float highlightExposureGain = 1.0f;
    // Look engine with a Look LUT: leave the Look LUT out of this dispatch (the picture before the chain's last
    // stage; the Ultra HDR gain map is measured on it). Ignored without a Look LUT. The default dispatch (false)
    // is unchanged. Builds a pipeline variant on first use.
    bool skipLookLut = false;

    // Complete transform from the exact upstream scene-linear camera-RGB
    // representation to linear ACEScg/AP1. Column-major, 9 floats. The caller
    // composes producer-specific baseline WB here when it is not already
    // represented in the RGB input. TonemapEngine never consumes CFA data.
    const float* cameraToWorkingColumnMajor3x3 = nullptr;
    // Per-frame controls. aePostGain is supplied externally by the exposure
    // controller through the application; TonemapEngine does not derive AE.
    TonemapParams params = TonemapPresets::NeutralBaseline().params;
};

// The Grade sliders packed for the UltraHDR HDR tap (gainmap.comp), std140
// vec4 x3: tone (Contrast, Highlights, Shadows, Midtones, -1..1), color
// (saturation, vibrance, vibrance strength, guard start), space (guard end,
// pivot, black, transfer id). In the grade space the engine renders with.
using GradeTapBlock = std::array<float, 12>;

struct TonemapRawRecordInfo {
    VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    TonemapRawFrame raw{};
    SrgbImageView output{};
    SrgbImageView monitor{};
    bool monitorEnabled = true;
    uint32_t frameSlot = 0;
    const float* cameraToWorkingColumnMajor3x3 = nullptr;
    TonemapParams params = TonemapPresets::NeutralBaseline().params;
};

class TonemapEngine {
   public:
    static bool validateCreateInfo(const TonemapCreateInfo& createInfo, const char** reason = nullptr) noexcept;
    static bool supportsNeutralLutTexture(VkPhysicalDevice physicalDevice) noexcept;
    static bool validateRecordInfo(const TonemapRecordInfo& recordInfo, uint32_t maxFramesInFlight,
                                   const char** reason = nullptr) noexcept;

    explicit TonemapEngine(const TonemapCreateInfo& createInfo);
    ~TonemapEngine();
    TonemapEngine(const TonemapEngine&) = delete;
    TonemapEngine& operator=(const TonemapEngine&) = delete;
    TonemapEngine(TonemapEngine&&) = delete;
    TonemapEngine& operator=(TonemapEngine&&) = delete;

    // Records only. No command-buffer begin/end, queue submit, fence wait,
    // device-idle call, image transition, or per-frame allocation.
    // The caller owns input/output images, synchronization and submission.
    // A frame slot must not be reused until prior GPU work using it completes.
    void record(const TonemapRecordInfo& recordInfo);
    void recordRaw(const TonemapRawRecordInfo& recordInfo);

    // Replaces the user LUT texels of an engine created with updatableUserLut.
    // The new chain must pack to the same layout (stage sizes, spaces,
    // placement, after action, intensity); returns false otherwise and the
    // caller rebuilds the engine. Each frame slot picks the new texels up the
    // next time it is recorded. Safe to call from any thread.
    bool updateUserLut(const lut::LutChain& chain);
    // Replaces the per-pixel look stage data of an engine created with lookStage (false otherwise). Same slot
    // pickup and threading rules as updateUserLut().
    bool updateLookStage(const look::LookPixelStageGpu& stage);
    // Replaces the look tonemap data (look::packTonemapper, same kind) of a look engine. Same slot pickup and
    // threading rules as updateUserLut().
    bool updateTonemapper(const std::vector<std::byte>& data);

    const TonemapConfig& config() const noexcept;
    // nullopt for AgX/LOG (no grade) or when every Grade slider is neutral.
    std::optional<GradeTapBlock> gradeTapBlock(const TonemapParams& params) const noexcept;
    uint32_t maxFramesInFlight() const noexcept;
    // Created with lookStage: the look engine owns the tone curve (callers drop a DCP's own curve).
    bool lookEngine() const noexcept;
    // Look engine whose chain ends in a Look LUT (TonemapCreateInfo::lookLut).
    bool lookLutActive() const noexcept;

   private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace tonemap
