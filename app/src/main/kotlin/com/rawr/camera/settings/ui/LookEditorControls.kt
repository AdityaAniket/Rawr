package com.rawr.camera.settings.ui

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.padding
import androidx.compose.runtime.Composable
import androidx.compose.runtime.MutableState
import androidx.compose.runtime.compositionLocalOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import com.rawr.camera.ui.CaptureColors
import com.rawr.camera.ui.CaptureText
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.unit.dp
import androidx.compose.runtime.remember
import com.rawr.camera.settings.model.LookControl
import com.rawr.camera.settings.model.LookSettings
import com.rawr.camera.settings.model.SigmoidPreset
import com.rawr.camera.settings.model.withSigmoidPreset
import kotlin.math.roundToInt

// Look Editor rows for every plain slider and choice the look engine implements (LookControl), grouped
// like darktable's modules.

internal fun lookEditorTag(slug: String) = SettingsTestTags.row("Rextone", slug)

/** Test tag slug of a control: its name in snake case (CbHueShift -> cb_hue_shift). */
private fun LookControl.slug(): String = name.replace(Regex("([a-z0-9])([A-Z])"), "$1_$2").lowercase()

/** The row whose hint is open; one at a time. The tab content provides it. */
internal val LocalOpenHint = compositionLocalOf { mutableStateOf<String?>(null) }

/** A row with a small "?" right after its title that opens [hint] under it; opening another row's hint closes this one. */
@Composable
internal fun Hinted(id: String, hint: String?, content: @Composable () -> Unit) {
    if (hint == null) { content(); return }
    val open: MutableState<String?> = LocalOpenHint.current
    val shown = open.value == id
    val mark: @Composable () -> Unit = {
        CaptureText("?", color = if (shown) CaptureColors.Accent else CaptureColors.Muted, size = 12,
            modifier = Modifier.clickable { open.value = if (shown) null else id }
                .padding(horizontal = 8.dp, vertical = 4.dp).testTag(lookEditorTag("hint_$id")))
    }
    Column {
        androidx.compose.runtime.CompositionLocalProvider(LocalTitleSuffix provides mark) { content() }
        if (shown) CaptureText(hint, color = CaptureColors.Muted, size = 11, maxLines = 8,
            textAlign = androidx.compose.ui.text.style.TextAlign.Start,
            modifier = Modifier.padding(start = 16.dp, end = 16.dp, bottom = 8.dp).testTag(lookEditorTag("hint_${id}_text")))
    }
}

/** One control: a switch for Off / On, a dropdown for other choices, a slider otherwise. */
@Composable
internal fun LookControlRow(
    look: LookSettings,
    set: (LookSettings) -> Unit,
    c: LookControl,
    label: String,
    step: Float = 1f,
    decimals: Int = 0,
    unit: String = "",
    trackColors: List<androidx.compose.ui.graphics.Color>? = null,
    hint: String? = null,
    enabled: Boolean = true
) {
    val choices = c.choices
    val tag = lookEditorTag(c.slug())
    Hinted(c.slug(), hint) { when {
        choices == listOf("Off", "On") ->
            SettingsSwitchRow(label, look[c] >= 0.5f, enabled = enabled, testTag = tag) { set(look.with(c, if (it) 1f else 0f)) }
        choices != null ->
            DropdownChoiceRow(label, look[c].roundToInt(), choices.indices.toList(), { choices[it] }, enabled = enabled, testTag = tag) {
                set(look.with(c, it.toFloat()))
            }
        else -> StandaloneNumericSliderRow(
            identity = "look_${c.name}", label = label, minimum = c.min, maximum = c.max, step = step,
            decimals = decimals, value = look[c], defaultValue = c.default, unit = unit, testTag = tag, trackColors = trackColors,
            enabled = enabled, onValueChange = { set(look.with(c, it)) }
        )
    } }
}

/** sigmoid: the preset in front, colour processing, display targets and primaries under "More". */
@Composable
internal fun SigmoidExtraRows(look: LookSettings, set: (LookSettings) -> Unit) {
    val current = SigmoidPreset.entries.firstOrNull { look.withSigmoidPreset(it) == look }
    DropdownChoiceRow("Preset", current, listOf<SigmoidPreset?>(null) + SigmoidPreset.entries,
        { it?.label ?: "custom" }, testTag = lookEditorTag("sigmoid_preset")) { p ->
        if (p != null) set(look.withSigmoidPreset(p))
    }
    CollapsibleSettingsCard("More", testTag = lookEditorTag("sigmoid_more")) {
        LookControlRow(look, set, LookControl.SigmoidMethod, "Color processing",
            hint = "Per channel is the simple default and can shift hues in bright areas. Preserve hue keeps hues steadier, at the cost of some saturation.")
        if (look[LookControl.SigmoidMethod] < 0.5f) {
            LookControlRow(look, set, LookControl.SigmoidHuePreservation, "Preserve hue", 0.5f, 1, " %",
                hint = "How strongly the original hue is held. 100 % is full protection, 0 % is plain per channel. Only used with Color processing set to per channel.")
        }
        LookControlRow(look, set, LookControl.SigmoidBlack, "Target black", 0.0001f, 4, " %",
            hint = "The darkest output level, as a percent of the display range. Leave at the default unless you are matching a particular display.")
        LookControlRow(look, set, LookControl.SigmoidWhite, "Target white", 1f, 0, " %",
            hint = "The brightest output level, as a percent of the display range. Leave at the default unless you are matching a particular display.")
        CollapsibleSettingsCard("Primaries", testTag = lookEditorTag("sigmoid_primaries")) {
            val attenuated = listOf(LookControl.SigmoidRedInset, LookControl.SigmoidGreenInset, LookControl.SigmoidBlueInset).any { look[it] != 0f }
            LookControlRow(look, set, LookControl.SigmoidRedInset, "Red attenuation", 0.1f, 1, " %",
                hint = "Pulls red toward neutral before the curve, so very saturated colours don't clip or turn harsh.")
            LookControlRow(look, set, LookControl.SigmoidRedRotation, "Red rotation", 0.1f, 1, "°",
                hint = "Turns red's hue before the curve. Small values shift the overall colour feel, for example warmer reds.")
            LookControlRow(look, set, LookControl.SigmoidGreenInset, "Green attenuation", 0.1f, 1, " %",
                hint = "Pulls green toward neutral before the curve.")
            LookControlRow(look, set, LookControl.SigmoidGreenRotation, "Green rotation", 0.1f, 1, "°",
                hint = "Turns green's hue before the curve.")
            LookControlRow(look, set, LookControl.SigmoidBlueInset, "Blue attenuation", 0.1f, 1, " %",
                hint = "Pulls blue toward neutral before the curve.")
            LookControlRow(look, set, LookControl.SigmoidBlueRotation, "Blue rotation", 0.1f, 1, "°",
                hint = "Turns blue's hue before the curve.")
            LookControlRow(look, set, LookControl.SigmoidPurity, "Recover purity", 0.1f, 1, " %", enabled = attenuated,
                hint = "Puts back, after the curve, the saturation that attenuation took out. Does nothing while all attenuation is 0.")
        }
    }
}

/** filmic rgb: the sliders that shape the curve, then grouped options under "More". */
@Composable
internal fun FilmicExtraRows(look: LookSettings, set: (LookSettings) -> Unit) {
    CollapsibleSettingsCard("More", testTag = lookEditorTag("filmic_more")) {
        SettingsGroup(title = "Linear section",
            description = "Latitude sets how wide the straight part of the curve is. Balance slides it toward the shadows or highlights, and does nothing while Latitude is near 0.") {
            FilmicLatitude(look, set)
            LookControlRow(look, set, LookControl.FilmicBalance, "Shadows ↔ highlights balance", 0.1f, 1, " %",
                enabled = look.filmicLatitude >= 1f,
                hint = "Slides the linear section toward the shadows or the highlights. Needs a Latitude of at least 1 %.")
        }
        SettingsGroup(title = "Roll-off") {
            LookControlRow(look, set, LookControl.FilmicAutoHardness, "Auto adjust hardness",
                hint = "Picks the roll-off shape to match the middle grey you set. Turn off to set Hardness yourself.")
            if (look[LookControl.FilmicAutoHardness] < 0.5f) {
                LookControlRow(look, set, LookControl.FilmicHardness, "Hardness", 0.01f, 2,
                    hint = "How fast the curve flattens at the ends. Higher is a more abrupt roll-off.")
            }
        }
        SettingsGroup(title = "Middle grey") {
            LookControlRow(look, set, LookControl.FilmicCustomGrey, "Use custom middle-gray values",
                hint = "Leave off unless your scene's middle grey is not the standard 18 %.")
            if (look[LookControl.FilmicCustomGrey] >= 0.5f) {
                LookControlRow(look, set, LookControl.FilmicGreySource, "Middle gray luminance", 0.01f, 2, " %")
                LookControlRow(look, set, LookControl.FilmicGreyTarget, "Target middle gray", 0.01f, 2, " %")
            }
        }
        SettingsGroup(title = "Display") {
            LookControlRow(look, set, LookControl.FilmicBlackTarget, "Target black luminance", 0.0001f, 4, " %",
                hint = "The darkest output level, as a percent of the display range.")
            LookControlRow(look, set, LookControl.FilmicWhiteTarget, "Target white luminance", 1f, 0, " %",
                hint = "The brightest output level, as a percent of the display range.")
            LookControlRow(look, set, LookControl.FilmicHighlights, "Contrast in highlights")
            LookControlRow(look, set, LookControl.FilmicShadows, "Contrast in shadows")
        }
        LookControlRow(look, set, LookControl.FilmicSaturation, "Extreme luminance saturation", 0.1f, 1, " %",
            hint = "Reduces colour in the very darkest and brightest areas so they don't look garish.")
    }
}

/** Filmic's Latitude slider, kept next to Balance. */
@Composable
private fun FilmicLatitude(look: LookSettings, set: (LookSettings) -> Unit) {
    val d = LookSettings()
    Hinted("filmic_latitude", "How wide the straight, linear part of the curve is. A smaller value gives a softer, longer roll-off.") {
        StandaloneNumericSliderRow(identity = "look_filmic_latitude", label = "Latitude", minimum = 0.01f, maximum = 99f, step = 0.01f,
            decimals = 2, value = look.filmicLatitude, defaultValue = d.filmicLatitude, unit = " %", testTag = lookEditorTag("filmic_latitude"),
            onValueChange = { set(look.copy(filmicLatitude = it)) })
    }
}

/** Profile curve: the DNG SDK render's exposure and shadows. */
@Composable
internal fun ProfileCurveRows(look: LookSettings, set: (LookSettings) -> Unit) {
    LookControlRow(look, set, LookControl.ProfileExposure, "Exposure", 0.01f, 2, " EV",
        hint = "Brightens or darkens before the camera profile's tone curve.")
    LookControlRow(look, set, LookControl.ProfileShadows, "Shadows", 0.1f, 1,
        hint = "How much the darkest tones are crushed. Higher values crush more.")
}

/** colour balance rgb: chroma, saturation and brilliance in the shadows, mid-tones and highlights (one of the three at a time). */
@Composable
internal fun ColorRangeRows(look: LookSettings, set: (LookSettings) -> Unit, which: Int) {
    val rows = when (which) {
        0 -> listOf(LookControl.CbChromaShadows, LookControl.CbChromaMidtones, LookControl.CbChromaHighlights)
        1 -> listOf(LookControl.CbSaturationShadows, LookControl.CbSaturationMidtones, LookControl.CbSaturationHighlights)
        else -> listOf(LookControl.CbBrillianceShadows, LookControl.CbBrillianceMidtones, LookControl.CbBrillianceHighlights)
    }
    listOf("Shadows", "Mid-tones", "Highlights").forEachIndexed { i, name ->
        LookControlRow(look, set, rows[i], name, 0.1f, 1, " %",
            hint = "Applies only to the ${name.lowercase()} range. Where each range starts and ends is set under Masks.")
    }
}

/** colour balance rgb masks: where the shadows, mid-tones and highlights ranges fall. */
@Composable
internal fun ColorMaskRows(look: LookSettings, set: (LookSettings) -> Unit) {
    LookControlRow(look, set, LookControl.CbShadowsWeight, "Shadows fall-off", 1f, 0, " %",
        hint = "How gradually the shadows range fades out at its edge.")
    LookControlRow(look, set, LookControl.CbHighlightsWeight, "Highlights fall-off", 1f, 0, " %",
        hint = "How gradually the highlights range fades out at its edge.")
    LookControlRow(look, set, LookControl.CbMaskGreyFulcrum, "Mask middle-gray fulcrum", 0.01f, 2, " %",
        hint = "The brightness where the shadows, mid-tones and highlights ranges are each at half strength. It sets where the picture is split.")
    LookControlRow(look, set, LookControl.CbWhiteFulcrum, "White fulcrum", 0.01f, 2, " EV",
        hint = "The brightness treated as white, in stops. It scales the Power controls; set it near the picture's brightest tones.")
    LookControlRow(look, set, LookControl.CbGreyFulcrum, "Contrast gray fulcrum", 0.01f, 2, " %",
        hint = "The brightness that Contrast leaves unchanged. Usually middle grey, about 18 %.")
}

/** The luminance, hue and chroma controls of a way: [which] 0 shadows (lift), 1 mid-tones (power), 2 highlights (gain), 3 global (offset). */
internal fun wayControls(which: Int): Triple<LookControl, LookControl, LookControl> = when (which) {
    0 -> Triple(LookControl.CbShadowsLuminance, LookControl.CbShadowsHue, LookControl.CbShadowsChroma)
    1 -> Triple(LookControl.CbPowerLuminance, LookControl.CbPowerHue, LookControl.CbPowerChroma)
    2 -> Triple(LookControl.CbHighlightsLuminance, LookControl.CbHighlightsHue, LookControl.CbHighlightsChroma)
    else -> Triple(LookControl.CbGlobalLuminance, LookControl.CbGlobalHue, LookControl.CbGlobalChroma)
}

/** colour balance rgb "4 ways" by the range each one grades, as sliders (see [wayControls]). */
@Composable
internal fun ColorWayRows(look: LookSettings, set: (LookSettings) -> Unit, which: Int, onWheel: () -> Unit) {
    val (y, h, c) = wayControls(which)
    val hues = remember { RextoneColourScale.hueRamp() }
    val hue = look[h].toDouble()
    val chroma = remember(hue) { RextoneColourScale.chromaRamp(hue) }
    LookControlRow(look, set, y, "Luminance", 0.01f, 2, " %")
    LookControlRow(look, set, h, "Hue", 0.5f, 1, "°", hues)
    LookControlRow(look, set, c, "Chroma", 0.01f, 2, " %", chroma)
    com.rawr.camera.ui.CaptureText("Wheel", color = com.rawr.camera.ui.CaptureColors.Accent, size = 11,
        modifier = androidx.compose.ui.Modifier.clickable(onClick = onWheel).padding(vertical = 6.dp).testTag(lookEditorTag("wheel_show")))
}

/** colour equalizer in darktable's slider view: hue, saturation or brightness per node (one at a time), then its options. */
@Composable
internal fun ColorEqualizerRows(look: LookSettings, set: (LookSettings) -> Unit, which: Int, onBars: () -> Unit = {}) {
    if (which == 3) {
        LookControlRow(look, set, LookControl.EqNodePlacement, "Node placement", 0.5f, 1, "°",
            hint = "Moves all eight colour points around the hue wheel together, to reach a colour that falls between them.")
        LookControlRow(look, set, LookControl.EqHueSmoothing, "Hue curve", 0.01f, 2,
            hint = "Above 1, changes blend more gradually between colours. Below 1, a colour is targeted more precisely, but noise is more likely.")
        LookControlRow(look, set, LookControl.EqWhiteLevel, "White level", 0.01f, 2, " EV",
            hint = "The brightest level the brightness edits can reach. Leave it at the default.")
        return
    }
    val first = listOf(LookControl.EqHueRed, LookControl.EqSatRed, LookControl.EqBrightRed)[which].ordinal
    val unit = if (which == 0) "°" else " %"
    val placement = look[LookControl.EqNodePlacement].toDouble()
    EQUALIZER_NODE_NAMES.forEachIndexed { k, name ->
        val colours = if (which == 0) remember(k, placement) { RextoneColourScale.nodeHueRamp(k, placement) } else null
        LookControlRow(look, set, LookControl.entries[first + k], name, 0.5f, 1, unit, colours)
    }
    com.rawr.camera.ui.CaptureText("Bars", color = com.rawr.camera.ui.CaptureColors.Accent, size = 11,
        modifier = androidx.compose.ui.Modifier.clickable(onClick = onBars).padding(vertical = 6.dp).testTag(lookEditorTag("eq_bars_show")))
}

/** Scene colour limit: darktable colour calibration's gamut handling. */
@Composable
internal fun SceneLimitRows(look: LookSettings, set: (LookSettings) -> Unit) {
    LookControlRow(look, set, LookControl.LimitOn, "Scene colour limit")
    if (look[LookControl.LimitOn] >= 0.5f) {
        LookControlRow(look, set, LookControl.LimitGamut, "Gamut compression", 0.01f, 2)
        LookControlRow(look, set, LookControl.LimitClip, "Clip negative RGB from gamut")
    }
}
