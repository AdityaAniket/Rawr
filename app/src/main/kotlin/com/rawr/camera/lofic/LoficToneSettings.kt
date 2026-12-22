package com.rawr.camera.lofic

import com.rawr.camera.settings.model.*
import com.rawr.camera.settings.preferences.CaptureLutPins

/** Resolve the lens at shutter time, including for the standalone camera opened from another lens. */
internal class LoficToneSettings(settings: SettingsValues) {
    private val lens = settings.lastLensId?.takeIf(settings::isLoficLens)
        ?: settings.lensProfiles?.firstOrNull { it.session.lofic }?.name ?: LOFIC_LENS_ID
    val photo = settings.withLensSelected(lens).copy(captureModeId = "photo")

    fun pinLut() = CaptureLutPins.acquire(photo.selectedLutProfile())

    // Keep LOFIC's import defaults for demosaic, denoise and optics.
    fun applyTo(values: SettingsValues) = values.copy(
        captureModeId = "photo",
        photoToneMapping = photo.photoToneMapping, autoKeyExposure = photo.autoKeyExposure,
        localToneShadowsEv = photo.localToneShadowsEv, localToneTuning = photo.localToneTuning,
        photoHighlightEnabled = photo.photoHighlightEnabled, photoHighlightMethod = photo.photoHighlightMethod,
        photoHighlightThreshold = photo.photoHighlightThreshold, photoHighlightCompression = photo.photoHighlightCompression,
        agxValues = photo.agxValues, agxLooks = photo.agxLooks, agxDrafts = photo.agxDrafts,
        userLutProfiles = photo.userLutProfiles, filmPresets = photo.filmPresets,
        ultraHdrEnabled = photo.ultraHdrEnabled
    ).withLook(photo.currentLook)
}
