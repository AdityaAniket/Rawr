#pragma once
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "develop/render/RenderDeviceContext.h"
#include "develop/render/RenderedStillTypes.h"
#include "develop/render/DcpRenderStage.h"
#include "develop/render/DynamicRangeStage.h"
#include "develop/render/GainMapFitStage.h"
#include "capture_sharpening/CaptureSharpening.h"
#include "capture_sharpening/FineDetail.h"
#include "local_tone/ExposureFusion.h"
#include "post_demosaic/PostDemosaicProcessor.h"
#include "post_demosaic/StillNoiseProbe.h"
#include "vulkan/ImageResources.h"
#include "vulkan/VulkanContext.h"
#include "tonemap/LookEngineSync.h"
#include "tonemap/RenderTransformLut.h"
namespace rawrcam::develop::rendered {
// Sole owner of images, mapped buffers, engines, assets and their cache keys.
class RenderResources final {
   public:
    using Diagnostic = std::function<void(const std::string&)>;
    RenderResources(std::string filesDir, Diagnostic diagnostic)
        : filesDir_(std::move(filesDir)), diagnostic_(std::move(diagnostic)) {}
    ~RenderResources() { reset(); }
    void releasePixels() noexcept;
    void reset() noexcept;
    void bind(const RenderDeviceContext& context) noexcept;
    // Builds the engines `rendered` needs, or keeps the ones that match. Returns the wall time.
    double prepareEngines(const RenderedStillContext& rendered);
    // prepareEngines' tone engine alone (the look's tables and pipelines, a few MB whatever the frame size). True when
    // it was already there.
    bool prepareTone(const RenderedStillContext& rendered);
    void setAssetManager(AAssetManager* assets) noexcept { assetManager_.store(assets); }
    void setEnginePersistenceEnabled(bool value) noexcept { enginePersistenceEnabled_.store(value); }
    [[nodiscard]] bool enginePersistenceEnabled() const noexcept { return enginePersistenceEnabled_.load(); }
    void setFilmIdleEvictSeconds(int seconds) noexcept { filmIdleEvictSeconds_.store(seconds); }
    RenderOutputView outputView() const noexcept;
    RenderDeviceContext deviceContext() const noexcept {
        return {physicalDevice_, device_, queue_, queueFamily_, queueSubmitMutex_};
    }
    bool holdsOutput() const noexcept { return output_.image != VK_NULL_HANDLE; }
    rawr::post::PostDemosaicProcessor& postDemosaic() { return *postDemosaic_; }
    tonemap::TonemapEngine& tone() { return *tonemap_; }
    // The look the tonemap engine renders when it runs the look engine (the look's tools alone, without the
    // sliders, plus its per-pixel stage), for the HDR gain map's look tap; null otherwise.
    // The tone engine is a look engine (it owns the tone curve).
    bool lookEngine() const noexcept { return lookSync_ != nullptr; }
    const tonemap::lut::Lut3D* lookTable() const noexcept { return lookTable_ ? &*lookTable_ : nullptr; }
    const tonemap::look::LookPixelStageGpu* lookStage() const noexcept { return lookStage_ ? &*lookStage_ : nullptr; }
    spektrafilm_native::SpektraFilm& film() { return *film_; }
    rawr::local_tone::ExposureFusionProcessor& localTone() { return *localTone_; }
    DynamicRangeStage& dynamicRange() { return *dynamicRange_; }
    rawr::capsharp::CaptureSharpening& captureSharpening() { return *captureSharpening_; }
    rawr::capsharp::FineDetail& fineDetail() { return *fineDetail_; }
    rawr::post::StillNoiseProbe& noiseProbe() { return *noiseProbe_; }
    gainmap::GainmapCompute& gainmap() { return *gainmap_; }
    RenderImageView output() const noexcept { return {output_.image, output_.view}; }
    VkFormat outputFormat() const noexcept { return outputFormat_; }
    RenderImageView map() const noexcept { return {map_.image, map_.view}; }
    RenderImageView glow() const noexcept { return {glowGain_.image, glowGain_.view}; }
    VkImageView prepareGlow(uint32_t width, uint32_t height);
    VkBuffer readbackBuffer() const noexcept { return readback_; }
    VkBuffer postDemosaicReadbackBuffer() const noexcept { return postDemosaicReadback_; }
    VkBuffer gainmapReadbackBuffer() const noexcept { return mapReadback_; }
    uint32_t gainmapStorageHeight() const noexcept {
        return mapStorageHeight_;
    }

    GainMapFitStage* gainMapFit() const noexcept { return fitThisCapture_ ? gainMapFit_.get() : nullptr; }
    bool ensureFilm(const RenderedStillContext& rendered);
    void destroyFilm() noexcept;

    void ensureLocalTone();
    // The look engine's Dynamic Range stage (pipelines persist like local tone; its scratch is pixel memory).
    void ensureDynamicRange();
    DcpRenderStage& dcpStage() {
        if (!dcpStage_) dcpStage_ = std::make_unique<DcpRenderStage>(physicalDevice_, device_);
        return *dcpStage_;
    }
    void ensureCaptureSharpening();
    // Fine-detail capture sharpening and the noise probe it gates on (experimental alternative to the above).
    void ensureFineDetail();
    void createPixels(const RenderedStillContext& rendered);
    // After the transfer fence and before CPU reads.
    void invalidateReadback();
    // Called by executeStillRender after the final fence, for every StillImageRenderer user (single-frame stills and
    // their recovery path, MFSR/HDR+ jobs, the RZSL writer), not only single-frame. Frees the tone, post-demosaic,
    // local-tone, capture-sharpening and glow resources and, unlike releasePixels(), the DCP stage, so it is rebuilt
    // on the next render. No-op while engine persistence is on, which is the app default.
    void releaseCompletedProcessing();

   private:
    void closeFilmAssets() noexcept;
    void emit(const std::string& line) const {
        if (diagnostic_) diagnostic_(line);
    }
    std::string filesDir_;
    Diagnostic diagnostic_;
    VkPhysicalDevice physicalDevice_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32_t queueFamily_ = 0;
    std::mutex* queueSubmitMutex_ = nullptr;

    rawrcam::vulkan::OwnedImage output_{};
    VkFormat outputFormat_ = VK_FORMAT_R8G8B8A8_UNORM;
    VkBuffer readback_ = VK_NULL_HANDLE;
    VkDeviceMemory readbackMemory_ = VK_NULL_HANDLE;
    void* mapped_ = nullptr;
    VkDeviceSize readbackBytes_ = 0;
    bool readbackCoherent_ = true;
    VkBuffer postDemosaicReadback_ = VK_NULL_HANDLE;
    VkDeviceMemory postDemosaicReadbackMemory_ = VK_NULL_HANDLE;
    void* postDemosaicMapped_ = nullptr;
    VkDeviceSize postDemosaicReadbackBytes_ = 0;
    bool postDemosaicReadbackCoherent_ = true;
    uint32_t postDemosaicWidth_ = 0;
    uint32_t postDemosaicHeight_ = 0;
    // Film glow-factor tap (full-res RGBA16F quotient, transient): written
    // by SpektraFilm when film+UltraHDR run with a linear scatter path
    // (halation/camera diffusion); consumed as the gain-map glow input so
    // glow carries HDR headroom with hue. Empty (null image) on the tonemap
    // path or when film has no scatter path: gain map uses the pure scene tap.
    rawrcam::vulkan::OwnedImage glowGain_{};
    // UltraHDR map resources (still-capture only, half res).
    rawrcam::vulkan::OwnedImage map_{};
    VkBuffer mapReadback_ = VK_NULL_HANDLE;
    VkDeviceMemory mapReadbackMemory_ = VK_NULL_HANDLE;
    void* mapMapped_ = nullptr;
    VkDeviceSize mapReadbackBytes_ = 0;
    bool mapReadbackCoherent_ = true;
    uint32_t mapWidth_ = 0;
    uint32_t mapHeight_ = 0;
    uint32_t mapStorageHeight_ = 0;
    std::unique_ptr<GainMapFitStage> gainMapFit_;
    bool fitThisCapture_ = false;
    std::unique_ptr<gainmap::GainmapCompute> gainmap_;
    VkDevice gainmapDevice_ = VK_NULL_HANDLE;
    std::unique_ptr<rawr::post::PostDemosaicProcessor> postDemosaic_;
    std::unique_ptr<tonemap::TonemapEngine> tonemap_;
    std::unique_ptr<rawrcam::tonemap_integration::LookEngineSync> lookSync_;  // after tonemap_: destroyed first
    static constexpr uint32_t kGainmapLookTableSize = 33;
    std::optional<tonemap::lut::Lut3D> lookTable_;
    std::optional<tonemap::look::LookPixelStageGpu> lookStage_;
    rawrcam::tonemap_integration::LookSpec lookTapSpec_;  // the look lookTable_ / lookStage_ were baked for
    void bakeLookTap();
    std::unique_ptr<DcpRenderStage> dcpStage_;
    // Local tone mapping (HDR+ Bracketed): small low-res images, rebuilt on
    // a device change.
    std::unique_ptr<rawr::local_tone::ExposureFusionProcessor> localTone_;
    VkDevice localToneDevice_ = VK_NULL_HANDLE;
    std::unique_ptr<DynamicRangeStage> dynamicRange_;  // its device is dynamicRange_->device()
    // Pipelines persist like local tone; the scratch is pixel memory and is
    // released with the other per-capture pixels.
    std::unique_ptr<rawr::capsharp::CaptureSharpening> captureSharpening_;
    VkDevice captureSharpeningDevice_ = VK_NULL_HANDLE;
    std::unique_ptr<rawr::capsharp::FineDetail> fineDetail_;
    std::unique_ptr<rawr::post::StillNoiseProbe> noiseProbe_;
    VkDevice fineDetailDevice_ = VK_NULL_HANDLE;
    // Rebuild match keys for engine persistence. Compared in start(); a
    // mismatch rebuilds that engine only (build-then-swap, so a failed build
    // keeps the previous engine).
    struct ToneKey {
        rawrcam::tonemap_integration::ColorRenderProfile profile{};
        std::string lutId;
        float strength = 1.0f;
        bool lookEngine = false;
        std::string lookLutId;  // the look's structure (sameLookStructure); the rest syncs into the engine
        uint32_t tonemapper = 0;
        bool rgba32f = false;
        VkDevice device = VK_NULL_HANDLE;
        bool operator==(const ToneKey& other) const noexcept;
    };
    struct PostDemosaicKey {
        uint32_t width = 0, height = 0, fccSteps = 0;
        bool normalized = false;
        float edgeSigma = 0.0f, chromaBound = 0.0f, defringe = 0.0f, defringeEdge = 0.02f, defringeLuma = 0.08f;
        VkDevice device = VK_NULL_HANDLE;
        bool operator==(const PostDemosaicKey& other) const noexcept;
    };
    ToneKey toneKey_;
    PostDemosaicKey postKey_;
    // A null engine always rebuilds, so no separate validity flags needed.
    std::atomic<bool> enginePersistenceEnabled_{false};
    // Still film engine (full-res arena, cached across shots per stock).
    // Null until first film still (or asset manager missing); tonemap is the
    // fallback. Evicted after kFilmIdleEvictSeconds without a still so
    // gigabytes of scratch don't sit resident while preview allocates.
    static constexpr int kFilmIdleEvictSeconds = 30;
    std::atomic<AAssetManager*> assetManager_{nullptr};
    std::unique_ptr<spektrafilm_native::SpektraFilm> film_;
    spektrafilm_native::FilmLook filmBaked_{};
    bool filmBakedDiagnostics_ = false;
    bool filmBakedTiled_ = false;
    std::chrono::steady_clock::time_point lastFilmUse_{};
    uint32_t filmArenaW_ = 0;
    uint32_t filmArenaH_ = 0;
    VkDevice filmDevice_ = VK_NULL_HANDLE;
    std::atomic<int> filmIdleEvictSeconds_{kFilmIdleEvictSeconds};
    struct FilmAssets {
        AAsset* hanatos = nullptr;
        AAsset* gamut = nullptr;
    };
    FilmAssets filmAssets_;
};
}  // namespace rawrcam::develop::rendered
