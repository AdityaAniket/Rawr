package com.rawr.camera.model

import com.rawr.camera.settings.model.LookSettings
import com.rawr.camera.settings.model.LookTonemap

/**
 * The compact strip and drawer for the look engine: render exposure, Local tone (its switch and Shadows, Highlights
 * and Contrast) and Dehaze (its switch and Strength). Everything else is edited in
 * Rextone. Keys are the strip's own; [applyLookStrip] writes them back.
 */
internal const val LOOK_STRIP_EXPOSURE_KEY = "renderExposure"
/** The strip and drawer label of the render exposure; the capture screen's own control is "EV". */
internal const val RENDER_EV_LABEL = "RENDER EV"
private const val LOCAL_TONE_ON = "localToneOn"
private const val DEHAZE_ON = "dehazeOn"

private fun param(
    key: String, label: String, value: Float, default: Float, min: Float, max: Float, step: Float, decimals: Int,
    signed: Boolean = false, unit: String = ""
): FilmSimQuickParam {
    val shown = formatFilmStripValue(value, if (signed) -1f else 0f, decimals)
    return FilmSimQuickParam(
        key = key, shortLabel = label, value = value, defaultValue = default, minimum = min, maximum = max,
        step = step, decimals = decimals, displayValue = shown + unit,
        isDefault = kotlin.math.abs(value - default) < 0.5f * step, displayDecimals = decimals, unit = unit
    )
}

/**
 * [saved] is the look as saved in the library: each control's reset value, and what the highlight and "modified"
 * compare against. Without one (a look not in the library) the defaults stand in.
 */
internal fun lookStripState(look: LookSettings, renderExposureTenths: Int, label: String, saved: LookSettings? = null): FilmSimQuickState {
    val ev = TonemapCatalog.renderExposure
    val d = saved ?: LookSettings()
    val params = LinkedHashMap<String, FilmSimQuickParam>()
    val exposure = mutableListOf<FilmStripItem>()
    val local = mutableListOf<FilmStripItem>()
    val dehaze = mutableListOf<FilmStripItem>()
    fun add(into: MutableList<FilmStripItem>, p: FilmSimQuickParam) {
        params[p.key] = p
        into += FilmStripItem.Numeric(p.key)
    }
    // Render exposure shifts the picture when it is rendered; it is not the capture screen's exposure compensation.
    add(exposure, param(LOOK_STRIP_EXPOSURE_KEY, RENDER_EV_LABEL, renderExposureTenths / 10f, ev.defaultValue, ev.minimum,
        ev.maximum, ev.step, ev.decimals, signed = true))
    local += FilmStripItem.Flag(LOCAL_TONE_ON)
    if (look.localToneOn) {
        // Range only acts while Automatic is on (the default): it is the span in stops the compression keeps.
        if (look.localToneAuto) add(local, param("localToneRange", "RANGE", look.localToneTarget, d.localToneTarget,
            LookSettings.DR_TARGET_MIN, LookSettings.DR_TARGET_MAX, 0.05f, 2, unit = " st"))
        add(local, param("localToneShadows", "SHADOWS", look.localToneShadows, d.localToneShadows, -100f, 100f, 0.5f, 1, signed = true))
        add(local, param("localToneHighlights", "HIGHLIGHTS", look.localToneHighlights, d.localToneHighlights, -100f, 100f, 0.5f, 1, signed = true))
        add(local, param("localToneDetail", "CONTRAST", look.localToneDetail, d.localToneDetail, -100f, 100f, 0.5f, 1, signed = true))
    }
    dehaze += FilmStripItem.Flag(DEHAZE_ON)
    if (look.dehazeOn) {
        add(dehaze, param("dehaze", "STRENGTH", look.dehaze * 100f, d.dehaze * 100f, 0f, 100f, 0.5f, 1, unit = "%"))
        add(dehaze, param("dehazeDistance", "DISTANCE", look.dehazeDistance, d.dehazeDistance, 0f, 1f, 0.01f, 2))
    }
    fun section(key: String, name: String, items: List<FilmStripItem>) =
        FilmSimQuickSection(key, name, listOf(FilmSimQuickSubsection(key, name, items)))
    val sections = listOf(section("light", "EXPOSURE", exposure), section("local", "LOCAL TONE", local), section("dehaze", "DEHAZE", dehaze))
    return FilmSimQuickState(
        activePresetName = label, selectedPresetId = null,
        modified = renderExposureTenths != 0 || params.values.any { !it.isDefault } || look.localToneOn != d.localToneOn || look.dehazeOn != d.dehazeOn,
        sections = sections, params = params,
        discretes = emptyMap(),
        flags = mapOf(LOCAL_TONE_ON to FilmSimQuickFlag(LOCAL_TONE_ON, "LOCAL TONE", look.localToneOn, d.localToneOn),
            DEHAZE_ON to FilmSimQuickFlag(DEHAZE_ON, "DEHAZE", look.dehazeOn, d.dehazeOn))
    )
}

/** The look with strip control [key] set to [value] (null: back to its value in [saved], else the default). Exposure is not a look field. */
internal fun applyLookStrip(look: LookSettings, key: String, value: Float?, saved: LookSettings? = null): LookSettings {
    val d = saved ?: LookSettings()
    fun v(default: Float) = value ?: default
    return when (key) {
        "dehazeDistance" -> look.copy(dehazeDistance = v(d.dehazeDistance).coerceIn(0f, 1f))
        "dehaze" -> look.copy(dehaze = (v(d.dehaze * 100f) / 100f).coerceIn(0f, 1f))
        "sigmoidContrast" -> look.copy(sigmoidContrast = v(d.sigmoidContrast).coerceIn(0.1f, 10f))
        "sigmoidSkew" -> look.copy(sigmoidSkew = v(d.sigmoidSkew).coerceIn(-1f, 1f))
        "filmicContrast" -> look.copy(filmicContrast = v(d.filmicContrast).coerceIn(0f, 5f))
        "filmicWhite" -> look.copy(filmicWhite = v(d.filmicWhite).coerceIn(0.1f, 16f))
        "filmicBlack" -> look.copy(filmicBlack = v(d.filmicBlack).coerceIn(-16f, -0.1f))
        "chroma" -> look.copy(chroma = v(0f).coerceIn(-100f, 100f))
        "vibrance" -> look.copy(vibrance = v(0f).coerceIn(-100f, 100f))
        "saturation" -> look.copy(saturation = v(0f).coerceIn(-100f, 100f))
        "brilliance" -> look.copy(brilliance = v(0f).coerceIn(-100f, 100f))
        "localToneRange" -> look.copy(localToneTarget = LookSettings.normaliseTarget(v(d.localToneTarget)))
        "localToneShadows" -> look.copy(localToneShadows = v(d.localToneShadows).coerceIn(-100f, 100f))
        "localToneHighlights" -> look.copy(localToneHighlights = v(d.localToneHighlights).coerceIn(-100f, 100f))
        "localToneDetail" -> look.copy(localToneDetail = v(d.localToneDetail).coerceIn(-100f, 100f))
        "lookLutStrength" -> look.copy(lookLutStrength = (v(100f) / 100f).coerceIn(0f, 1f))
        else -> look
    }
}

/** The look with strip flag [key] set: the Local tone or the Dehaze switch. */
internal fun applyLookStripFlag(look: LookSettings, key: String, enabled: Boolean): LookSettings = when (key) {
    LOCAL_TONE_ON -> look.copy(localToneOn = enabled)
    DEHAZE_ON -> look.copy(dehazeOn = enabled)
    else -> look
}

/** Tonemaps the strip offers as its tabs; Technical LUT needs a LUT choice, so it stays in the Look Editor. */
internal val LookStripTonemaps: List<LookTonemap> = LookTonemap.entries.filter { it != LookTonemap.TechnicalLut }
