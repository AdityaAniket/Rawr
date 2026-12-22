// Tone/LUT/color-mode controls.
#include "diagnostics/logging/NativeLog.h"
#include "session/SessionEngine.h"
#include "tonemap/ColorRenderProfile.h"

namespace rawrcam::session {

void SessionEngine::setAssetManager(AAssetManager* assetManager) {
    std::lock_guard<std::mutex> lock(mu_);
    replayAssetManager_ = assetManager;
    look_.setAssetManager(assetManager);
    capture_.single().setFilmAssetManager(assetManager);
    capture_.multiframe().setFilmAssetManager(assetManager);
}

void SessionEngine::setColorRenderProfile(uint32_t profileId, std::string importedProfileId) {
    rawrcam::tonemap_integration::ColorRenderProfile profile{};
    if (!rawrcam::tonemap_integration::colorRenderProfileFromId(profileId, &profile)) {
        LOGW("Rejected invalid color render profile id=%u", profileId);
        return;
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (videoSession_.ready()) return;
    if (realtime_.setColorRenderProfile(profile, std::move(importedProfileId))) {
        tonemap::TonemapParams probe{};
        rawrcam::tonemap_integration::applyRenderProfile(profile, probe);
        sceneReferredRender_.store(probe.renderTransform == tonemap::RenderTransform::Log, std::memory_order_relaxed);
        videoSession_.renderLutChanged();
        // Also refreshes processing cached between recordings.
        {
            try {
                const auto renderLut = look_.videoRenderLut();
                videoSession_.updateRenderLut(renderLut ? &*renderLut : nullptr);
            } catch (const std::exception& error) {
                appendDiagnostic(std::string("VIDEO_RENDER_LUT_UPDATE_FAIL error=") + error.what());
                videoSession_.stop();
            }
        }
        appendDiagnostic(std::string("COLOR_RENDER_PROFILE selected=") +
                         rawrcam::tonemap_integration::colorRenderProfileName(profile));
    }
}

// Settings > Experimental > Look Engine (viewfinder + video; stills carry it in their capture recipe).
void SessionEngine::setLookEngineEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(mu_);
    if (videoSession_.ready()) return;
    const bool changed = realtime_.setLookEngine(enabled);
    lookEngineActive_.store(look_.lookEngine(), std::memory_order_relaxed);
    if (!changed) return;
    videoSession_.renderLutChanged();
    try {
        const auto renderLut = look_.videoRenderLut();
        videoSession_.updateRenderLut(renderLut ? &*renderLut : nullptr);
    } catch (const std::exception& error) {
        appendDiagnostic(std::string("VIDEO_RENDER_LUT_UPDATE_FAIL error=") + error.what());
        videoSession_.stop();
    }
    appendDiagnostic(std::string("LOOK_ENGINE enabled=") + (enabled ? "1" : "0"));
}

// The look engine's look (viewfinder + video; stills carry it in their capture recipe). A new tonemap kind or
// Look LUT rebuilds the engines, which waits for the next recording; anything else syncs live.
void SessionEngine::setLook(rawrcam::tonemap_integration::LookSpec spec) {
    std::lock_guard<std::mutex> lock(mu_);
    const auto* current = look_.look();
    if (videoSession_.ready() && current && !rawrcam::tonemap_integration::sameLookStructure(spec, *current)) return;
    videoSession_.requestLook(spec);
    if (!realtime_.setLook(std::move(spec))) return;
    videoSession_.renderLutChanged();
    try {
        const auto renderLut = look_.videoRenderLut();
        videoSession_.updateRenderLut(renderLut ? &*renderLut : nullptr);
    } catch (const std::exception& error) {
        appendDiagnostic(std::string("VIDEO_RENDER_LUT_UPDATE_FAIL error=") + error.what());
        videoSession_.stop();
    }
}

void SessionEngine::setMonitoringOverlay(uint32_t mode, float focusSensitivity) {
    std::lock_guard<std::mutex> lock(mu_);
    monitoringCoordinator_.setOverlay(mode, focusSensitivity);
}
void SessionEngine::setScopePresentationState(const rawrcam::monitoring::ScopePresentationState& state) {
    std::lock_guard<std::mutex> lock(mu_);
    monitoringCoordinator_.setScopePresentationState(state);
    swapchainRenderer_.setScopePresentationState(state);
}

void SessionEngine::setColorMode(const std::string& mode) {
    std::lock_guard<std::mutex> lock(mu_);
    colorMode_ = mode.empty() ? "auto" : mode;
    realtime_.coordinator().setColorMode(colorMode_);
    appendDiagnostic("COLOR_MODE mode=" + colorMode_ + " owner=native_color_module");
}

void SessionEngine::setFilmSimEnabled(bool enabled) { look_.setFilmSimEnabled(enabled); }

void SessionEngine::setViewfinderDivisor(uint32_t divisor) { look_.setViewfinderDivisor(divisor); }

void SessionEngine::setFilmSimLook(const spektrafilm_native::FilmLook& look) { look_.setFilmSimLook(look); }

void SessionEngine::setFilmCompareLook(const spektrafilm_native::FilmLook* look, int mode) {
    look_.setFilmCompare(look, mode);
}

void SessionEngine::setQuickToneNativeValue(int target, float value) { look_.setQuickToneNativeValue(target, value); }

void SessionEngine::setTonemapParameters(float exposureEV, float blackPointEV, float shadowLiftEV, float midtoneLiftEV,
                                         float contrast, float whitePointEV, float highlightBiasEV, float saturation,
                                         float vibrance) {
    look_.setTonemapParameters(exposureEV, blackPointEV, shadowLiftEV, midtoneLiftEV, contrast, whitePointEV,
                               highlightBiasEV, saturation, vibrance);
}

void SessionEngine::setAgxParameters(const float* values) { look_.setAgxParameters(values); }

}  // namespace rawrcam::session
