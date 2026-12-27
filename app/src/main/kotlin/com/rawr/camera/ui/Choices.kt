package com.rawr.camera.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.IntrinsicSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.rawr.camera.i18n.tr
import com.rawr.camera.model.Orientation

/**
 * Rawr 17U fork (Paulo, Dec 19: one logic for every control): a key with several values
 * opens them to pick from, as FORMAT does, instead of stepping to the next value on each tap. In the Dock layout the
 * choices open in the tray of keys; elsewhere in a drop-down at the key (held sideways, the app's turned panel).
 */
internal class ChoiceItem(
    /** As the key shows it ("30", "10 FPS", "MATRIX"). */
    val value: String,
    /** A short name under it in the tray, and beside it in the drop-down; "" for none. */
    val name: String,
    val selected: Boolean,
    val tag: String,
    val pick: () -> Unit
)

/** Opens [items]: the Dock tray (returns false), or tells the key to show its [ChoiceMenu] (returns true). */
internal fun openChoices(id: String, title: String, items: List<ChoiceItem>, help: String? = null): Boolean {
    if (!DockLayout.active) return true
    DockTray.toggle(DockTray.Spec(id, title, items.map { DockTray.Item(it.value, it.name, it.selected, it.tag, it.pick) }, help))
    return false
}

/** The drop-down for the layouts without the tray; host it inside the key's own box so it opens at the key. */
@Composable
internal fun ChoiceMenu(open: Boolean, onDismiss: () -> Unit, title: String, items: List<ChoiceItem>, orientation: Orientation) {
    if (!open) return
    val haptics = LocalCaptureHaptics.current
    fun label(i: ChoiceItem) = if (i.name.isEmpty()) tr(i.value) else tr(i.value) + "  ·  " + tr(i.name)
    if (orientation == Orientation.Landscape) {
        // The Activity stays portrait: a drop-down would read sideways, so the app's own turned panel opens instead.
        val gap = with(androidx.compose.ui.platform.LocalDensity.current) { 52.dp.roundToPx() }
        androidx.compose.ui.window.Popup(
            alignment = Alignment.TopStart,
            offset = androidx.compose.ui.unit.IntOffset(0, gap),
            onDismissRequest = onDismiss,
            properties = androidx.compose.ui.window.PopupProperties(focusable = true)
        ) {
            val shape = RoundedCornerShape(12.dp)
            val maxAlong = androidx.compose.ui.platform.LocalConfiguration.current.screenWidthDp.dp - 24.dp
            Column(
                Modifier
                    .uprightPanelInLandscape(orientation)
                    .background(Color.Black.copy(alpha = .85f), shape)
                    .border(1.dp, CaptureColors.Outline, shape)
                    .heightIn(max = maxAlong)
                    .verticalScroll(rememberScrollState())
                    .width(IntrinsicSize.Max)
                    .padding(vertical = 4.dp)
            ) {
                Text(tr(title), color = CaptureColors.Muted, fontSize = 10.sp,
                    modifier = Modifier.padding(start = 10.dp, end = 10.dp, top = 4.dp))
                items.forEach { i ->
                    Text(
                        label(i),
                        color = if (i.selected) CaptureColors.Accent else Color.White,
                        fontWeight = if (i.selected) FontWeight.Bold else FontWeight.Normal,
                        fontSize = 12.sp,
                        maxLines = 1,
                        modifier = Modifier
                            .fillMaxWidth()
                            .clickable {
                                haptics.selection()
                                onDismiss()
                                i.pick()
                            }
                            .padding(horizontal = 10.dp, vertical = 5.dp)
                            .testTag(i.tag)
                    )
                }
            }
        }
    } else DropdownMenu(expanded = true, onDismissRequest = onDismiss) {
        Text(tr(title), color = CaptureColors.Muted, fontSize = 11.sp, modifier = Modifier.padding(horizontal = 12.dp, vertical = 4.dp))
        items.forEach { i ->
            DropdownMenuItem(
                text = {
                    Text(
                        label(i),
                        color = if (i.selected) CaptureColors.Accent else Color.Unspecified,
                        fontWeight = if (i.selected) FontWeight.Bold else FontWeight.Normal
                    )
                },
                onClick = {
                    haptics.selection()
                    onDismiss()
                    i.pick()
                },
                modifier = Modifier.testTag(i.tag)
            )
        }
    }
}

/** Peaking's three states to pick from, for its key and the VIEW sheet's chip. */
internal fun peakingChoices(state: com.rawr.camera.model.CaptureUiState, dispatch: com.rawr.camera.architecture.CaptureDispatch): List<ChoiceItem> {
    val on = com.rawr.camera.model.OverlayMode.Peaking in state.armedOverlays
    val always = on && com.rawr.camera.model.OverlayMode.PeakingAlways in state.armedOverlays
    // Peaking off drops ALWAYS too (CaptureReducer).
    fun toggle(overlay: com.rawr.camera.model.OverlayMode) = dispatch(com.rawr.camera.architecture.ToggleOverlayArmed(overlay))
    fun set(peaking: Boolean, stay: Boolean) {
        if (peaking != on) toggle(com.rawr.camera.model.OverlayMode.Peaking)
        if (peaking && stay != always) toggle(com.rawr.camera.model.OverlayMode.PeakingAlways)
    }
    return listOf(
        ChoiceItem("OFF", "", !on, "peaking_off") { set(peaking = false, stay = false) },
        ChoiceItem("FOCUS", "", on && !always, "peaking_focus") { set(peaking = true, stay = false) },
        ChoiceItem("ALWAYS", "", always, "peaking_always") { set(peaking = true, stay = true) }
    )
}

internal fun com.rawr.camera.model.WaveformMode.keyLabel(): String = when (this) {
    com.rawr.camera.model.WaveformMode.Luma -> "LUMA"
    com.rawr.camera.model.WaveformMode.RgbOverlay -> "RGB"
    com.rawr.camera.model.WaveformMode.RgbParade -> "PARADE"
}

/** The waveform, off or in one of its modes, for the SCOPE key. */
internal fun scopeChoices(state: com.rawr.camera.model.CaptureUiState, dispatch: com.rawr.camera.architecture.CaptureDispatch): List<ChoiceItem> {
    val wave = com.rawr.camera.model.ScopeType.Waveform
    val on = wave in state.activeScopes
    fun toggle() = dispatch(com.rawr.camera.architecture.ToggleScope(wave))
    return listOf(ChoiceItem("OFF", "", !on, "scope_off") { if (on) toggle() }) +
        com.rawr.camera.model.WaveformMode.entries.map { m ->
            ChoiceItem(m.keyLabel(), "", on && m == state.waveformMode, "scope_${m.name}") {
                dispatch(com.rawr.camera.architecture.SetWaveformMode(m))
                if (!on) toggle()
            }
        }
}

/**
 * The VIEW sheet's open list (Paulo, Dec 25): a chip's choices take the chips' place inside the sheet, with a key back to
 * them. They opened in the tray under it, which closed the sheet: the other options were gone.
 */
internal class SheetList {
    class Open(val title: String, /** What a long press on any of them says. */ val help: String, val items: () -> List<ChoiceItem>)
    var open by androidx.compose.runtime.mutableStateOf<Open?>(null)
}
internal val LocalSheetList = androidx.compose.runtime.compositionLocalOf<SheetList?> { null }
