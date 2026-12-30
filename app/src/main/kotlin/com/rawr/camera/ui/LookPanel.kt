package com.rawr.camera.ui

import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyListState
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import com.rawr.camera.architecture.CaptureDispatch
import com.rawr.camera.architecture.ScrubTone
import com.rawr.camera.architecture.SetRenderExposureTenths
import com.rawr.camera.model.CaptureUiState
import com.rawr.camera.model.FilmSimQuickState
import com.rawr.camera.model.RenderProfileQuickState
import com.rawr.camera.model.RenderProfileSelection
import com.rawr.camera.model.ToneParameter
import com.rawr.camera.model.TonemapCatalog
import com.rawr.camera.model.TonemapParam
import com.rawr.camera.model.formatFilmStripValue
import java.util.Locale
import kotlin.math.roundToInt

/**
 * Rawr 17U fork (Paulo, Dec 28): LOOK on the dock's screens, a panel as the options' (PanelKeys.kt): the looks in a row and
 * under them every value of the one in use, as the keys of the strip a swipe up opens - a sideways drag changes it in place, a
 * tap gives the panel's place to its ruler. An AgX look shows its main parameters, ADV the rest. Classic keeps the
 * sheet with tabs (LookSheetPanel).
 */
@Composable
internal fun LookPanel(
    profiles: RenderProfileQuickState,
    state: CaptureUiState,
    onSelectProfile: (RenderProfileSelection) -> Unit,
    dispatch: CaptureDispatch,
    onClose: () -> Unit,
    modifier: Modifier = Modifier
) {
    val label = if (profiles.look != null) profiles.looks.firstOrNull { it.id == profiles.activeLookId }?.name ?: "RAWR NTRL"
        else profiles.options.firstOrNull { it.id == profiles.selectedId }?.label ?: "RAWR NTRL"
    val agx = profiles.agx?.let { com.rawr.camera.model.agxStripState(it, state.renderExposureTenths, label) }
    val tones = remember { ToneSteps() }
    val values = if (profiles.log) emptyList() else if (agx != null) agxItems(agx, dispatch) else toneItems(state, tones, dispatch)
    val hand = remember { TuneHand() }
    var adv by remember(agx == null) { mutableStateOf(false) }
    val nav = remember { ParamsNav() }
    val all = if (agx != null && adv) paramItems(agx, nav, merged = true, agxEdits(dispatch)) else values

    val modified = !profiles.log && (state.renderExposureTenths != 0 || profiles.agx?.modified == true ||
        TonemapCatalog.tone.any { !TonemapCatalog.isDefault(state, requireNotNull(it.param)) })
    // RESET: every value back to its default; the ones it replaced are kept for 5 seconds, while the key reads UNDO.
    var undo by remember { mutableStateOf<LookSnapshot?>(null) }
    LaunchedEffect(undo) {
        if (undo != null) {
            kotlinx.coroutines.delay(5_000)
            undo = null
        }
    }
    val reset = PanelItem(if (undo != null) "UNDO" else "RESET", "", undo != null, "look_sheet_reset",
        "Reset: every value of the look back to its default (the look stays). UNDO brings them back for 5 seconds.",
        if (undo != null) "Undo the reset" else "Reset the look's values", dim = undo == null && !modified) {
        val before = undo
        tones.forget()
        if (before != null) { before.restore(dispatch); undo = null }
        else if (modified) { undo = LookSnapshot.of(state, agx); resetLook(state, agx, dispatch) }
    }

    ValuePanel("look_panel", hand, all.filterIsInstance<TuneItem>(), onClose, modifier) {
        LooksRow(profiles, onSelectProfile)
        if (agx != null && adv) ParamsRows(agx, nav, merged = true, all, hand) { adv = false }
        else if (values.isNotEmpty()) {
            // The nine values and RESET, or AgX's eight, ADV and RESET: two rows of five.
            val extra = if (agx == null) listOf(reset) else listOf(
                PanelItem("ADV", "", false, "look_agx_adv", "ADV: every parameter of the AgX look.", "All AgX parameters") { adv = true }, reset)
            (values + extra).chunked(5).forEach { ValueRow(it, hand) }
        }
    }
}

/** AgX's changes: the exposure is the render's, the rest AgX's own controls. */
private fun agxEdits(dispatch: CaptureDispatch) = ParamEdits(
    scrub = { key, value -> dispatchAgx(dispatch, key, value) },
    help = { agxHelp(it, LOOK_VALUE_TAIL) },
    name = { AgxNames[it] }
)

private val AgxNames = mapOf(com.rawr.camera.model.AGX_STRIP_EXPOSURE_KEY to "EV", "contrast" to "CONTRAST", "shoulderPower" to "SHOULDER",
    "toePower" to "TOE", "pivotEv" to "PIVOT", "pivotOutput" to "PIVOT OUT", "shoulderStart" to "SHLD START", "toeStart" to "TOE START",
    "targetWhite" to "WHITE OUT", "targetBlack" to "BLACK OUT", "gamma" to "GAMMA", "lookBrightness" to "BRIGHTNESS",
    "lookSaturation" to "SATURATION", "preserveHue" to "KEEP HUE")

/** The looks by their whole name; more than four move sideways, the row starting by the one in use. */
@Composable
private fun LooksRow(profiles: RenderProfileQuickState, onSelect: (RenderProfileSelection) -> Unit) {
    val help = "Look: the picture's tones and colours, for the JPEG and the viewfinder. Tap one to use it."
    val looks = if (profiles.look != null) profiles.looks.map { l ->
        PanelItem(l.name, "", l.id == profiles.activeLookId, CaptureTestTags.renderProfile("saved_look_${l.id}"), help, "Look ${l.name}",
            enabled = !profiles.locked) { onSelect(RenderProfileSelection.SavedLook(l.id)) }
    } else profiles.options.map { o ->
        PanelItem(o.label, "", o.id == profiles.selectedId, CaptureTestTags.renderProfile(o.id.key), help, "Look ${o.label}",
            enabled = !profiles.locked, dim = !o.enabled) { onSelect(o.id) }
    }
    if (looks.size <= 4) { PanelRow(looks); return }
    val list = remember { LazyListState((looks.indexOfFirst { it.active } - 1).coerceAtLeast(0)) }
    BoxWithConstraints(Modifier.fillMaxWidth()) {
        val width = maxWidth / 3.7f  // the next one shows in part: there are more
        LazyRow(Modifier.fillMaxWidth().height(PanelKeyHeight), state = list) {
            items(looks.size, key = { looks[it].tag }) { PanelKey(looks[it], Modifier.width(width)) }
        }
    }
}

/**
 * The tone actions are steps from the value in the state, which comes back a moment after each: a fast drag counts from the
 * value it last set, not from one it has already left.
 */
private class ToneSteps {
    private class Set(val value: Int, val at: Long)
    private val last = HashMap<ToneParameter, Set>()

    fun forget() = last.clear()

    /** The step that takes [parameter], [committed] in the state, to [target]. */
    fun to(parameter: ToneParameter, committed: Int, target: Int): Int {
        val now = android.os.SystemClock.uptimeMillis()
        val from = last[parameter]?.takeIf { now - it.at < 1_000 }?.value ?: committed
        last[parameter] = Set(target, now)
        return target - from
    }
}

internal const val LOOK_VALUE_TAIL = " Drag sideways to change it, or tap for the ruler; a double tap puts it back."

private fun toneHelp(param: ToneParameter?): String = when (param) {
    null -> "EV: makes the picture brighter or darker. The RAW is untouched."
    ToneParameter.Highlights -> "Highlights: the bright areas, such as skies, brighter (+) or darker (-)."
    ToneParameter.Shadows -> "Shadows: the dark areas, brighter (+) or darker (-)."
    ToneParameter.Midtones -> "Midtones: what is neither bright nor dark, brighter (+) or darker (-)."
    ToneParameter.Contrast -> "Contrast: more (+) or less (-) difference between bright and dark."
    ToneParameter.Saturation -> "Saturation: stronger (+) or weaker (-) colours, all alike."
    ToneParameter.Vibrance -> "Vibrance: stronger (+) or weaker (-) colours, mostly the pale ones."
    ToneParameter.Whites -> "Whites: the brightest end of the picture, up (+) or down (-)."
    ToneParameter.Blacks -> "Blacks: the darkest end of the picture, up (+) or down (-)."
}

private fun ev(value: Float) = "%+.1f".format(Locale.US, value)
private fun signed(value: Float) = value.roundToInt().let { if (it > 0) "+$it" else "$it" }

private fun evItem(tenths: Int, help: String, dispatch: CaptureDispatch): TuneItem {
    val p = TonemapCatalog.renderExposure
    return TuneItem("look_value_${p.jsonKey}", "EV", ev(tenths / 10f), help, true,
        TuneScale(tenths / 10f, p.defaultValue, p.minimum, p.maximum, p.step, ::ev) {
            dispatch(SetRenderExposureTenths((it * 10f).roundToInt()))
        })
}

private fun toneItems(state: CaptureUiState, steps: ToneSteps, dispatch: CaptureDispatch): List<TuneItem> =
    listOf(evItem(state.renderExposureTenths, toneHelp(null) + LOOK_VALUE_TAIL, dispatch)) + TonemapCatalog.tone.map { p: TonemapParam ->
        val param = requireNotNull(p.param)
        val value = TonemapCatalog.valueOf(state, param)
        TuneItem("look_value_${p.jsonKey}", p.longLabel.uppercase(Locale.ROOT), signed(value.toFloat()), toneHelp(param) + LOOK_VALUE_TAIL, true,
            TuneScale(value.toFloat(), p.defaultValue, p.minimum, p.maximum, p.step, ::signed) {
                val step = steps.to(param, value, it.roundToInt())
                if (step != 0) dispatch(ScrubTone(param, step))
            }, spacing = 4.dp)
    }

private val AgxMain = listOf("whiteEv" to "WHITE", "blackEv" to "BLACK", "contrast" to "CONTRAST", "toePower" to "TOE",
    "shoulderPower" to "SHOULDER", "lookSlope" to "SLOPE", "lookSaturation" to "SATURATION")

private fun agxItems(agx: FilmSimQuickState, dispatch: CaptureDispatch): List<TuneItem> {
    val exposure = agx.params[com.rawr.camera.model.AGX_STRIP_EXPOSURE_KEY]
    fun help(key: String) = agxHelp(key, LOOK_VALUE_TAIL).orEmpty()
    return listOfNotNull(exposure?.let { evItem((it.value * 10f).roundToInt(), help(it.key), dispatch) }) +
        AgxMain.mapNotNull { (key, name) ->
            val p = agx.params[key] ?: return@mapNotNull null
            TuneItem("look_value_$key", name, p.displayValue, help(key), true,
                TuneScale(p.value, p.defaultValue, p.minimum, p.maximum, p.step, {
                    formatFilmStripValue(it * p.displayScale, p.minimum * p.displayScale, p.displayDecimals) + p.unit
                }) { dispatchAgx(dispatch, key, it) })
        }
}
