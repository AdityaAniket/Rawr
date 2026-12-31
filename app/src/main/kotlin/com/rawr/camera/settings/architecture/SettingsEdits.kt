package com.rawr.camera.settings.architecture

import com.rawr.camera.settings.model.*

/** Shared edit rules for global settings, capture shortcuts, and independent renderer recipes. */
/**
 * Selects a film preset without losing edits: the look being left is kept as its draft when it differs from its
 * preset, and the target comes back as its draft if it has one. Selecting the active preset reverts it.
 */
internal fun SettingsValues.withFilmPreset(id: String): SettingsValues {
    val preset = (FilmFactoryPresets.all + filmPresets).firstOrNull { it.id == id } ?: return this
    val from = selectedFilmPreset()
    val current = filmValues()
    val kept = if (from == null || from.id == id) filmDrafts
        else if (current != from.look) filmDrafts + (from.id to current) else filmDrafts - from.id
    val look = if (from?.id == id) preset.look else kept[id] ?: preset.look
    return withFilmEdit { it.copy(filmSimLook = look, selectedFilmPresetId = preset.id, filmDrafts = kept - id) }
}

internal fun SettingsValues.withFilmNumeric(
    action: SetFilmSimNumericValue,
    quantize: Boolean = false,
    enableGrain: Boolean = false
): SettingsValues {
    val value = if (quantize) {
        val spec = FilmSimSpecs.forParameter(action.parameter)
        val factor = Math.pow(10.0, spec.decimals.coerceIn(0, 3).toDouble()).toFloat()
        kotlin.math.round(action.value.coerceIn(spec.minimum, spec.maximum) * factor) / factor
    } else action.value
    var look = filmValues().withNumeric(action.copy(value = value))
    if (enableGrain && action.parameter == FilmSimNumericParameter.GrainAmount) look = look.copy(grainEnabled = true)
    return withFilmEdit { it.copy(filmSimLook = look) }
}

internal fun SettingsValues.withFilmDiscrete(action: SetFilmSimDiscreteValue): SettingsValues =
    withFilmEdit { it.copy(filmSimLook = it.filmSimLook.withDiscrete(action)) }

/** Rawr 17U fork: a film sheet card's edit of the whole film look (stock, paper, filter, grain, halation, RESET). */
internal fun SettingsValues.withFilmLook(edit: (FilmSimLook) -> FilmSimLook): SettingsValues =
    withFilmEdit { it.copy(filmSimLook = edit(it.filmSimLook)) }

internal fun SettingsValues.withFilmFlag(action: SetFilmSimFlag): SettingsValues =
    withFilmEdit { it.copy(filmSimLook = it.filmSimLook.withFlag(action)) }

internal fun SettingsValues.editActiveProfileTone(edit: (ProfileTone) -> ProfileTone): SettingsValues {
    if (isLogActive) return this
    if (regularRenderProfile() == ColorRenderProfile.SRgb) return copy(srgbTone = edit(srgbTone))
    if (regularRenderProfile() == ColorRenderProfile.Rec709) return copy(rec709Tone = edit(rec709Tone))
    // AgX skips the display tone controls; only render exposure applies.
    if (regularRenderProfile() == ColorRenderProfile.AgX)
        return copy(agxTone = ProfileTone(renderExposure = edit(agxTone).renderExposure))
    val selected = selectedLutProfile()
    return if (selected == null) copy(rawrBaseTone = edit(rawrBaseTone)) else copy(
        userLutProfiles = userLutProfiles.map { if (it.id == selected.id) it.copy(tone = edit(it.tone)) else it }
    )
}

/** Edits the active AgX preset's control; ignored unless AgX is the active profile. */
internal fun SettingsValues.withAgxValue(parameter: AgxParameter, value: Float): SettingsValues {
    if (!isAgxActive() || !value.isFinite()) return this
    val preset = regularAgxPreset()
    val next = AgxCatalog.sanitized(activeAgxValues().with(parameter, value), preset.defaults)
    // A look that carries its own AgX values keeps the edit in the look.
    if (lookEngineEnabled && effectiveLook().agx != null) return withLookAgx(AgxLookData(preset, next))
    return copy(agxValues = agxValues + (preset to next))
}

/** Restores the control to the selected saved look, or the built-in preset default. */
internal fun SettingsValues.withAgxDefault(parameter: AgxParameter): SettingsValues =
    withAgxValue(parameter, activeAgxDefaults().valueOf(parameter))

/** Commits only changed capture fields; unrelated settings edited by another screen are retained. */
internal fun SettingsValues.withCapturePreferenceChanges(
    before: com.rawr.camera.model.CaptureUiState,
    after: com.rawr.camera.model.CaptureUiState
): SettingsValues = copy(
    jpegEnabled = if (before.jpegEnabled != after.jpegEnabled) after.jpegEnabled else jpegEnabled,
    dngEnabled = if (before.dngEnabled != after.dngEnabled) after.dngEnabled else dngEnabled,
    gridMode = if (before.grid != after.grid) after.grid else gridMode,
    armedOverlays = if (before.armedOverlays != after.armedOverlays) after.armedOverlays else armedOverlays,
    falseColorManual = if (before.falseColorManual != after.falseColorManual) after.falseColorManual else falseColorManual,
    activeScopes = if (before.activeScopes != after.activeScopes) after.activeScopes else activeScopes,
    waveformMode = if (before.waveformMode != after.waveformMode) after.waveformMode else waveformMode,
    experimentalMultiframeEnabled = if (before.experimentalMultiframeEnabled != after.experimentalMultiframeEnabled)
        after.experimentalMultiframeEnabled else experimentalMultiframeEnabled,
    captureModeId = if (before.captureMode != after.captureMode) after.captureMode.persistedId() else captureModeId,
    videoResolutionId = if (before.videoResolution != after.videoResolution) after.videoResolution.persistedId() else videoResolutionId,
    videoLogEnabled = if (before.videoLogEnabled != after.videoLogEnabled) after.videoLogEnabled else videoLogEnabled,
    videoEncoder = if (before.videoAspect != after.videoAspect) videoEncoder.copy(aspect = after.videoAspect) else videoEncoder,
    photoAspectId = if (before.photoAspect != after.photoAspect) after.photoAspect.id else photoAspectId,
    teleZoomMm = if (before.teleZoomMm != after.teleZoomMm) after.teleZoomMm else teleZoomMm,
    videoFps = if (before.videoFps != after.videoFps) videoFpsOrDefault(after.videoFps) else videoFps,
    selfTimer = if (before.selfTimer != after.selfTimer) after.selfTimer else selfTimer
).let { if (before.filmSimEnabled != after.filmSimEnabled) it.withFilmOn(after.filmSimEnabled) else it }

/** Rawr 17U fork: opened in [mode] by Android; when the saved mode is the other one, its [lens] comes with it. */
internal fun SettingsValues.openedIn(mode: com.rawr.camera.model.CaptureMode, lens: String?): SettingsValues {
    if (captureModeForId(captureModeId) == mode) return this
    val opened = copy(captureModeId = mode.persistedId())
    return if (lens.isNullOrBlank()) opened else opened.withLensSelected(lens)
}

internal fun SettingsValues.capturePreferences(lenses: List<LensProfile> = emptyList()) = com.rawr.camera.architecture.RestoreCapturePreferences(
    jpegEnabled = jpegEnabled,
    dngEnabled = dngEnabled,
    grid = gridMode,
    armedOverlays = armedOverlays,
    falseColorManual = falseColorManual,
    activeScopes = activeScopes,
    waveformMode = waveformMode,
    filmSimEnabled = filmOn(),
    experimentalMultiframeEnabled = experimentalMultiframeEnabled,
    hdrPlusBracketedSelected =
        activeMultiframeTuning.mergeAlgorithm == com.rawr.camera.settings.model.MultiframeMergeAlgorithm.HdrPlusBracketed,
    multiframeAlgorithm = activeMultiframeTuning.mergeAlgorithm,
    multiframeFrames = activeMultiframeFrames(lenses),
    captureLayout = captureControlLayout,
    captureMode = captureModeForId(captureModeId),
    videoResolution = videoResolutionForId(videoResolutionId),
    videoFps = videoFpsOrDefault(videoFps),
    videoLogEnabled = videoLogEnabled,
    videoAspect = videoEncoder.sanitized().aspect,
    photoAspect = com.rawr.camera.model.PhotoAspect.fromId(photoAspectId),
    teleZoomMm = teleZoomMm,
    selfTimer = selfTimer
)
