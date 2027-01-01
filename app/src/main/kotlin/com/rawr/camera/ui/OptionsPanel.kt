package com.rawr.camera.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.semantics.ProgressBarRangeInfo
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.progressBarRangeInfo
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.semantics.setProgress
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.rawr.camera.architecture.CaptureDispatch
import com.rawr.camera.architecture.CaptureQuickEvent
import com.rawr.camera.architecture.ToggleFalseColor
import com.rawr.camera.architecture.ToggleOverlayArmed
import com.rawr.camera.architecture.ToggleScope
import com.rawr.camera.i18n.tr
import com.rawr.camera.model.CaptureUiState
import com.rawr.camera.model.OverlayMode
import com.rawr.camera.model.ScopeType
import com.rawr.camera.model.ViewfinderQuickState
import com.rawr.camera.settings.model.MultiframeTuning
import com.rawr.camera.settings.model.RawrMaxShutter
import com.rawr.camera.settings.model.RawrMetering
import kotlin.math.abs
import kotlin.math.ceil
import kotlin.math.roundToInt

/**
 * Rawr 17U fork (Paulo, Dec 28): what a swipe down from the picture's top third opens on the dock's screens, all of it in
 * view at once (it was a sheet with tabs, ViewfinderQuickPanel, which Classic keeps). FRAMES, the photos merged on this
 * lens, is a key of its own over the others. What shows on the screen (the values row, the read-out, the lens bar) is in
 * Settings > Display & Control.
 */
@Composable
internal fun OptionsPanel(
    quick: ViewfinderQuickState,
    spotActive: Boolean,
    onEvent: (CaptureQuickEvent) -> Unit,
    state: CaptureUiState,
    dispatch: CaptureDispatch,
    onClose: () -> Unit,
    modifier: Modifier = Modifier
) {
    val nightOn by com.rawr.camera.night.NightSettings.modeOn.collectAsState()
    val meterKey = DockLayout.hasKey("meter", quick.isVideo, nightOn)
    val maxFrames = if (quick.frameLimit > 0) quick.frameLimit else 100
    val defaultFrames = MultiframeTuning().maxFrames.coerceIn(1, maxFrames)
    val reset = rememberLensReset(quick.lensId.orEmpty(), onEvent,
        if (quick.multiframeEnabled && !quick.isVideo) defaultFrames else null)
    val items = panelOptions(quick, spotActive, onEvent, state, dispatch, meterKey, reset)
    val touches = remember { PanelTouches() }
    ClosesByItself(touches, onClose)
    PanelSurface("quick_sheet", onClose, modifier.countsTouches(touches)) {
        if (!quick.isVideo) FramesKey(
            quick.frames.coerceIn(1, maxFrames), maxFrames, defaultFrames,
            enabled = !quick.locked && quick.multiframeEnabled && maxFrames > 1
        ) { onEvent(CaptureQuickEvent.SetMultiframeFrames(it)) }
        val list = remember { SheetList() }
        var listRow by remember { mutableIntStateOf(0) }
        var at = 0
        panelRows(items.size, 4).forEachIndexed { row, count ->
            val keys = items.subList(at, at + count)
            at += count
            val open = list.open?.takeIf { listRow == row }
            // A key's values take the place of its row; the other keys stay where they are.
            if (open != null) Box(Modifier.fillMaxWidth().padding(horizontal = 2.dp, vertical = 2.dp)) {
                SheetListRow(open, 4.dp, PanelKeyHeight - 4.dp) { list.open = null }
            } else PanelRow(keys) { item ->
                val choices = item.choices
                if (choices == null) item.onTap()
                else { listRow = row; list.open = SheetList.Open(item.label, item.help, choices) }
            }
        }
    }
}

private fun onOff(on: Boolean) = if (on) "ON" else "OFF"

private fun panelOptions(
    quick: ViewfinderQuickState, spotActive: Boolean, onEvent: (CaptureQuickEvent) -> Unit,
    state: CaptureUiState, dispatch: CaptureDispatch, meterKey: Boolean, reset: LensReset
): List<PanelItem> = buildList {
    val free = !quick.locked
    val rawrAe = quick.rawrAeEnabled
    val ae = if (rawrAe) "RAWR" else "DEVICE"
    add(PanelItem("AUTO EXPOSURE", ae, rawrAe, CaptureTestTags.RAIL_AE, HELP_AE, "Auto exposure $ae. Tap to switch.", free) {
        onEvent(CaptureQuickEvent.ToggleRawrAe)
    })
    // Only where METER has no key of its own on the screen; it is Rawr AE's.
    if (!meterKey) add(PanelItem("METERING", if (spotActive) "SPOT" else quick.metering.railLabel(), spotActive && rawrAe,
        CaptureTestTags.RAIL_METERING, HELP_METERING, "Metering ${quick.metering.label}. Tap to choose.", free && rawrAe,
        choices = {
            RawrMetering.entries.map { m ->
                ChoiceItem(m.railLabel(), "", m == quick.metering, "metering_${m.name}") { onEvent(CaptureQuickEvent.SetMetering(m)) }
            }
        }))
    if (!quick.isVideo) {
        add(PanelItem("MAX SHUTTER", quick.maxShutter.railLabel(), rawrAe && quick.maxShutter != RawrMaxShutter.Auto,
            "quick_panel_max_shutter", HELP_SHUT, "Slowest auto shutter ${quick.maxShutter.label}. Tap to choose.", free && rawrAe,
            choices = {
                RawrMaxShutter.entries.map { s ->
                    ChoiceItem(s.railLabel(), "", s == quick.maxShutter, "max_shutter_${s.name}") { onEvent(CaptureQuickEvent.SetMaxShutter(s)) }
                }
            }))
        add(PanelItem("OWN MF", onOff(quick.ownMultiframe), quick.ownMultiframe, "quick_panel_own_mf", HELP_PANEL_OWN_MF,
            "Own multiframe settings for this lens: ${onOff(quick.ownMultiframe)}. Tap to switch.", free && quick.multiframeEnabled) {
            onEvent(CaptureQuickEvent.ToggleOwnMultiframe)
        })
        add(PanelItem("OWN LOOK", onOff(quick.ownLook), quick.ownLook, "quick_panel_own_look", HELP_OWN_LOOK,
            "Own look for this lens: ${onOff(quick.ownLook)}. Tap to switch.", free) { onEvent(CaptureQuickEvent.ToggleOwnLook) })
    }
    val peaking = OverlayMode.Peaking in state.armedOverlays
    val peak = if (!peaking) "OFF" else if (OverlayMode.PeakingAlways in state.armedOverlays) "ALWAYS" else "FOCUS"
    add(PanelItem("PEAKING", peak, peaking, CaptureTestTags.monitorArm("peaking"), HELP_PEAKING, "Peaking $peak. Tap to choose.",
        choices = { peakingChoices(state, dispatch) }))
    val levels = listOf("peaking.low" to "LOW", "peaking.normal" to "NORMAL", "peaking.high" to "HIGH")
    val level = levels.indexOfFirst { it.first == PeakingLevelState.id }.coerceAtLeast(0)
    add(PanelItem("PEAK LEVEL", levels[level].second, false, CaptureTestTags.monitorArm("peaking_level"), HELP_PEAK_LEVEL,
        "Peaking sensitivity ${levels[level].second}. Tap to choose.",
        choices = {
            levels.mapIndexed { i, l ->
                ChoiceItem(l.second, "", i == level, "peaking_level_$i") { onEvent(CaptureQuickEvent.SetPeakingSensitivity(l.first)) }
            }
        }))
    listOf(
        Triple("HIGHLIGHTS", OverlayMode.RawHighlights, HELP_RAW_HL),
        Triple("SHADOWS", OverlayMode.TonemapShadows, HELP_TONEMAP_S)
    ).forEach { (label, overlay, help) ->
        val on = overlay in state.armedOverlays
        add(PanelItem(label, onOff(on), on, CaptureTestTags.monitorArm(overlay.name.lowercase()), help,
            "$label overlay ${onOff(on)}. Tap to switch.") { dispatch(ToggleOverlayArmed(overlay)) })
    }
    add(PanelItem("FALSE COLOUR", onOff(state.falseColorManual), state.falseColorManual, CaptureTestTags.monitorArm("false_color"),
        HELP_FALSE_COLOR, "False colour ${onOff(state.falseColorManual)}. Tap to switch.") { dispatch(ToggleFalseColor) })
    val waveOn = ScopeType.Waveform in state.activeScopes
    val wave = if (waveOn) state.waveformMode.keyLabel() else "OFF"
    add(PanelItem("WAVEFORM", wave, waveOn, CaptureTestTags.scope(ScopeType.Waveform.name), HELP_SCOPES, "Waveform $wave. Tap to choose.",
        choices = { scopeChoices(state, dispatch) }))
    val vector = ScopeType.Vectorscope in state.activeScopes
    add(PanelItem("VECTORSCOPE", onOff(vector), vector, CaptureTestTags.scope(ScopeType.Vectorscope.name), HELP_SCOPES,
        "Vectorscope ${onOff(vector)}. Tap to switch.") { dispatch(ToggleScope(ScopeType.Vectorscope)) })
    add(PanelItem("RESET LENS", reset.lens, false, "quick_panel_reset", HELP_RESET,
        "Reset ${reset.lens} exposure, white balance and focus to automatic", free, onHold = reset.hold, onTap = reset.tap))
}

/** The frames a finger at [x] of [width] fills, of [max]. */
internal fun framesAt(x: Float, width: Float, max: Int): Int = ceil(x / width.coerceAtLeast(1f) * max).toInt().coerceIn(1, max)

/**
 * FRAMES: a small frame for each photo of the merge. A touch anywhere on the key fills them up to the finger, a slide moves
 * them with it, a click at each; a double tap goes back to the default, a long press explains.
 */
@Composable
internal fun FramesKey(frames: Int, max: Int, default: Int, enabled: Boolean, onSet: (Int) -> Unit) {
    val haptics = LocalCaptureHaptics.current
    val showHelp = rememberControlHelp()
    var live by remember { mutableStateOf<Int?>(null) }
    var held by remember { mutableStateOf(false) }
    // The number set shows at once; the settings bring it back a moment later.
    LaunchedEffect(frames, live, held) {
        if (!held && live != null) {
            if (live != frames) kotlinx.coroutines.delay(1_000)
            live = null
        }
    }
    val now by rememberUpdatedState(frames)
    val set by rememberUpdatedState(onSet)
    val on by rememberUpdatedState(enabled)
    val shown = (live ?: frames).coerceIn(1, max)
    Column(
        Modifier.fillMaxWidth().height(52.dp).alpha(if (enabled) 1f else .4f).testTag("quick_panel_frames").dockCell(false)
            .pointerInput(max, default) {
                var lastTap = -10_000L
                awaitEachGesture {
                    val down = awaitFirstDown()
                    val edge = 9.dp.toPx()
                    fun at(x: Float) = framesAt(x - edge, size.width - 2 * edge, max)
                    var sliding = false
                    fun fill(x: Float) {
                        val next = at(x)
                        if (next != (live ?: now)) { live = next; haptics.sliderTick() }
                    }
                    var lifted = false
                    // Until the finger moves, lifts or has been down long enough to ask what the key does.
                    val decided: Boolean? = withTimeoutOrNull(viewConfiguration.longPressTimeoutMillis) {
                        var waiting = true
                        while (waiting) {
                            val change = awaitPointerEvent().changes.firstOrNull { it.id == down.id }
                            val dx = abs((change ?: down).position.x - down.position.x)
                            val dy = abs((change ?: down).position.y - down.position.y)
                            if (change == null) waiting = false
                            else if (dy > viewConfiguration.touchSlop && dy > dx) waiting = false  // the panel's swipe down
                            else if (dx > viewConfiguration.touchSlop) {
                                waiting = false
                                sliding = true
                                if (on) { held = true; haptics.selection(); fill(change.position.x) }
                                change.consume()
                            } else if (!change.pressed) { waiting = false; lifted = true }
                        }
                        true
                    }
                    if (lifted) {
                        if (on) {
                            val time = down.uptimeMillis
                            val next = if (time - lastTap < viewConfiguration.doubleTapTimeoutMillis) default else at(down.position.x)
                            lastTap = time
                            if (next != (live ?: now)) haptics.selection()
                            live = next
                            set(next)
                        }
                    } else if (sliding) {
                        while (true) {
                            val change = awaitPointerEvent().changes.firstOrNull { it.id == down.id } ?: break
                            change.consume()
                            if (!change.pressed) break
                            if (on) fill(change.position.x)
                        }
                        if (on) live?.let { set(it) }
                        held = false
                    } else if (decided == null) {
                        showHelp(HELP_PANEL_FRAMES)
                    }
                }
            }
            .semantics {
                contentDescription = "Frames $shown of $max"
                progressBarRangeInfo = ProgressBarRangeInfo(shown.toFloat(), 1f..max.toFloat().coerceAtLeast(2f), (max - 2).coerceAtLeast(0))
                if (enabled) setProgress { set(it.roundToInt().coerceIn(1, max)); true }
            }
            .padding(horizontal = 9.dp, vertical = 6.dp),
        verticalArrangement = Arrangement.SpaceBetween
    ) {
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalAlignment = Alignment.CenterVertically) {
            Text(tr("FRAMES"), color = overPicture(DockLayout.Label), fontFamily = CaptureMono, fontWeight = FontWeight.SemiBold,
                fontSize = 8.sp, lineHeight = 10.sp, letterSpacing = .5.sp, maxLines = 1)
            Row(verticalAlignment = Alignment.Bottom) {
                Text("$shown", color = overPicture(Color(0xFFE4E5E8)), fontFamily = CaptureMono, fontWeight = FontWeight.SemiBold,
                    fontSize = 14.sp, lineHeight = 16.sp, maxLines = 1)
                Text(" / $max", color = overPicture(DockLayout.Label), fontFamily = CaptureMono, fontWeight = FontWeight.SemiBold,
                    fontSize = 9.sp, lineHeight = 14.sp, maxLines = 1)
            }
        }
        val accent = DockLayout.Accent
        Canvas(Modifier.fillMaxWidth().height(16.dp)) {
            val gap = 2.dp.toPx()
            val w = (size.width - gap * (max - 1)) / max
            val r = CornerRadius(minOf(3.dp.toPx(), w / 3f))
            val line = 1.dp.toPx()
            for (i in 0 until max) {
                val x = i * (w + gap)
                if (i < shown) drawRoundRect(accent, Offset(x, 0f), Size(w, size.height), r)
                else drawRoundRect(Color.White.copy(alpha = .22f), Offset(x + line / 2, line / 2), Size(w - line, size.height - line), r, style = Stroke(line))
            }
        }
    }
}

internal const val HELP_PANEL_FRAMES =
    "Frames: how many photos are merged into one on this lens. More is cleaner, but takes longer. Tap or slide to choose; a double tap goes back to the default. Each lens has its limit (200 MP: 3). Needs MULTI-F."
private const val HELP_PANEL_OWN_MF =
    "Own multiframe: ON gives this lens its own merge settings and number of frames; OFF uses the shared ones."
