package com.rawr.camera.ui

import com.rawr.camera.i18n.tr
import androidx.compose.foundation.background
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.Layout
import androidx.compose.ui.layout.onGloballyPositioned
import androidx.compose.ui.layout.layout
import androidx.compose.ui.layout.onSizeChanged
import androidx.compose.ui.layout.positionInParent
import androidx.compose.ui.layout.ParentDataModifier
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.unit.Density
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.role
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.Constraints
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.rawr.camera.architecture.CaptureQuickEvent
import com.rawr.camera.model.HighlightQuickMode
import com.rawr.camera.model.HIGHLIGHT_THRESHOLD_DEFAULT
import com.rawr.camera.model.ViewfinderQuickState
import com.rawr.camera.settings.model.CaptureSharpeningLevel
import com.rawr.camera.settings.model.RawrMaxShutter
import com.rawr.camera.settings.model.RawrMetering

/** Lower rank = kept first when the rail runs out of height. */
private class RailRank(val rank: Int) : ParentDataModifier {
    override fun Density.modifyParentData(parentData: Any?): Any = this@RailRank
}

private fun Modifier.railRank(rank: Int): Modifier = this.then(RailRank(rank))

/**
 * Right-edge rail above the compact strips, two vertical levels. Level 1 is
 * MTR / AE / HL (MTR only with Rawr AE). Tapping HL swaps the upper chips for
 * HL's own levels, MODE / THR / CMP (THR and CMP only for Opposed), and HL
 * becomes BACK. HL stays at the bottom either way so it never moves. Under
 * height pressure (scopes) chips drop by rank, top-most levels first.
 */
@Composable
internal fun ViewfinderQuickRail(
    quick: ViewfinderQuickState,
    spotActive: Boolean,
    onEvent: (CaptureQuickEvent) -> Unit,
    /** Width of the AF column below; chips are exactly one column wide so they stack over AF. */
    chipWidth: Dp,
    modifier: Modifier = Modifier
) {
    var highlightOpen by remember { mutableStateOf(false) }
    val enabled = !quick.locked
    val highlight = quick.highlight
    // Same inset as the param row, so the chips sit in its last (AF) column.
    RailLayout(modifier.padding(end = CaptureDimens.CompactParamRowEdgeInset)) {
        if (highlightOpen) {
            if (highlight.mode == HighlightQuickMode.Opposed) {
                // Spec ranges mirror the Settings sliders; coarser steps keep a scrub short.
                StripNumericItem(
                    key = "rail_highlight_compression",
                    shortLabel = "CMP",
                    value = highlight.compression,
                    display = highlight.compression.toInt().toString(),
                    isDefault = highlight.compression == highlight.compressionDefault,
                    defaultValue = highlight.compressionDefault,
                    min = 0f, max = 300f, step = 5f, decimals = 0,
                    onScrub = { onEvent(CaptureQuickEvent.SetHighlightCompression(it)) },
                    onReset = { onEvent(CaptureQuickEvent.SetHighlightCompression(highlight.compressionDefault)) },
                    modifier = Modifier.railRank(4).width(chipWidth).alpha(if (enabled) 1f else .4f),
                    testTag = CaptureTestTags.RAIL_HIGHLIGHT_COMPRESSION
                )
                StripNumericItem(
                    key = "rail_highlight_threshold",
                    shortLabel = "THR",
                    value = highlight.threshold,
                    display = "%.2f".format(java.util.Locale.US, highlight.threshold),
                    isDefault = highlight.threshold == HIGHLIGHT_THRESHOLD_DEFAULT,
                    defaultValue = HIGHLIGHT_THRESHOLD_DEFAULT,
                    min = .5f, max = 2f, step = .05f, decimals = 2,
                    onScrub = { onEvent(CaptureQuickEvent.SetHighlightThreshold(it)) },
                    onReset = { onEvent(CaptureQuickEvent.SetHighlightThreshold(HIGHLIGHT_THRESHOLD_DEFAULT)) },
                    modifier = Modifier.railRank(3).width(chipWidth).alpha(if (enabled) 1f else .4f),
                    testTag = CaptureTestTags.RAIL_HIGHLIGHT_THRESHOLD
                )
            }
            val nextMode = HighlightQuickMode.entries[(highlight.mode.ordinal + 1) % HighlightQuickMode.entries.size]
            RailChip(
                value = highlight.mode.railLabel(),
                label = "MODE",
                active = highlight.mode != HighlightQuickMode.Off,
                enabled = enabled,
                description = "Highlight reconstruction ${highlight.mode.name}. Tap to choose.",
                tag = CaptureTestTags.RAIL_HIGHLIGHT_MODE,
                choices = {
                                HighlightQuickMode.entries.map { m ->
                                    ChoiceItem(m.railLabel(), "", m == highlight.mode, "hl_mode_${m.name}") { onEvent(CaptureQuickEvent.SetHighlightMode(m)) }
                                }
                            },
                help = HELP_HL_MODE,
                modifier = Modifier.railRank(2),
                width = chipWidth
            ) { onEvent(CaptureQuickEvent.SetHighlightMode(nextMode)) }
        } else {
            if (quick.rawrAeEnabled) {
                val next = RawrMetering.entries[(quick.metering.ordinal + 1) % RawrMetering.entries.size]
                RailChip(
                    value = if (spotActive) "SPOT" else quick.metering.railLabel(),
                    label = "MTR",
                    active = spotActive,
                    enabled = enabled,
                    description = "Metering ${quick.metering.label}" +
                        (if (spotActive) ", overridden by spot" else "") + ". Tap to choose.",
                    tag = CaptureTestTags.RAIL_METERING,
                            choices = {
                        RawrMetering.entries.map { m ->
                            ChoiceItem(m.railLabel(), "", m == quick.metering, "metering_${m.name}") { onEvent(CaptureQuickEvent.SetMetering(m)) }
                        }
                    },
                help = HELP_METERING,
                    modifier = Modifier.railRank(2),
                    width = chipWidth
                ) { onEvent(CaptureQuickEvent.SetMetering(next)) }
            }
            RailChip(
                value = if (quick.rawrAeEnabled) "RAWR" else "DEVICE",
                label = "AE",
                active = quick.rawrAeEnabled,
                enabled = enabled,
                description = "Auto exposure ${if (quick.rawrAeEnabled) "Rawr" else "Device"}. Tap to switch.",
                tag = CaptureTestTags.RAIL_AE,
                help = HELP_AE,
                modifier = Modifier.railRank(0),
                width = chipWidth
            ) { onEvent(CaptureQuickEvent.ToggleRawrAe) }
        }
        RailChip(
            value = if (highlightOpen) "BACK" else highlight.mode.railLabel(),
            label = "HL",
            active = !highlightOpen && highlight.mode != HighlightQuickMode.Off,
            enabled = true,
            description = if (highlightOpen) "Back from highlight reconstruction."
            else "Highlight reconstruction ${highlight.mode.name}. Tap to adjust.",
            tag = CaptureTestTags.RAIL_HIGHLIGHT,
                help = HELP_HL,
            modifier = Modifier.railRank(1),
            width = chipWidth
        ) { highlightOpen = !highlightOpen }
    }
}

/**
 * Children are emitted top to bottom. The best-ranked ones that fit the height
 * are kept, placed bottom-up in emission order and right-aligned.
 */
@Composable
private fun RailLayout(modifier: Modifier, content: @Composable () -> Unit) {
    Layout(content, modifier) { measurables, constraints ->
        val loose = constraints.copy(minWidth = 0, minHeight = 0, maxHeight = Constraints.Infinity)
        val placeables = measurables.map { it.measure(loose) }
        val ranks = measurables.mapIndexed { i, m -> (m.parentData as? RailRank)?.rank ?: i }
        // Same gap as between the exposure columns, between chips and under the rail.
        val gap = CaptureDimens.ControlGap.roundToPx()
        val shown = BooleanArray(placeables.size)
        var height = 0
        for (i in placeables.indices.sortedBy { ranks[it] }) {
            if (height + placeables[i].height + gap > constraints.maxHeight) break
            height += placeables[i].height + gap
            shown[i] = true
        }
        val width = placeables.filterIndexed { i, _ -> shown[i] }.maxOfOrNull { it.width } ?: 0
        layout(width, height) {
            var y = height
            for (i in placeables.indices.reversed()) {
                if (!shown[i]) continue
                y -= placeables[i].height + gap
                placeables[i].place(width - placeables[i].width, y)
            }
        }
    }
}

@Composable
private fun RailChip(
    value: String,
    label: String,
    active: Boolean,
    enabled: Boolean,
    description: String,
    tag: String,
    width: Dp,
    help: String,
    modifier: Modifier = Modifier,
    /** Rawr 17U fork: a double tap puts the chip back to its default, as the NIGHT / DRIVE row's keys do. */
    onDoubleClick: (() -> Unit)? = null,
    /** Rawr 17U fork: the chip's values to pick from; a tap opens them (Choices.kt) instead of [onClick]. */
    choices: (() -> List<ChoiceItem>)? = null,
    onClick: () -> Unit
) {
    val haptics = LocalCaptureHaptics.current
    val showHelp = rememberControlHelp()
    val sheetList = LocalSheetList.current
    var choicesOpen by androidx.compose.runtime.remember { androidx.compose.runtime.mutableStateOf(false) }
    Box(
        modifier
            .width(width)
            .height(StripDimens.ParamRowHeight)
            .alpha(if (enabled) 1f else .4f)
            .testTag(tag)
            .viewfinderChip()
            .captureCombinedClickable(
                shape = CaptureTextRippleShape,
                enabled = enabled,
                role = Role.Button,
                onLongClickLabel = "Explain",
                onLongClick = { showHelp(help) },
                onDoubleClick = onDoubleClick?.let { reset -> { haptics.selection(); reset() } }
            ) {
                haptics.selection()
                if (choices == null) onClick()
                else if (sheetList != null && DockLayout.active) sheetList.open = SheetList.Open(label, help, choices)
                else if (openChoices(tag, label, choices(), help)) choicesOpen = true
            }.semantics { contentDescription = description },
        contentAlignment = Alignment.Center
    ) {
        if (choices != null) ChoiceMenu(choicesOpen, { choicesOpen = false }, label, choices(),
            com.rawr.camera.model.Orientation.Portrait)
        StripTwoLineItem(
            valueText = value,
            valueColor = if (active) CaptureColors.AccentSoft else Color.White.copy(alpha = .95f),
            labelText = label,
            rolls = true
        )
    }
}

internal fun HighlightQuickMode.railLabel(): String = when (this) {
    HighlightQuickMode.Off -> "OFF"
    HighlightQuickMode.Propagation -> "PROP"
    HighlightQuickMode.Opposed -> "OPP"
}

/** Short enough for a 56dp chip at 10sp. */
internal fun RawrMaxShutter.railLabel(): String = if (this == RawrMaxShutter.Auto) "AUTO" else label

internal fun CaptureSharpeningLevel.railLabel(): String = when (this) {
    CaptureSharpeningLevel.Low -> "LOW"
    CaptureSharpeningLevel.Medium -> "MED"
    CaptureSharpeningLevel.Sharp -> "SHARP"
    CaptureSharpeningLevel.Sharpest -> "MAX"
}

internal fun RawrMetering.railLabel(): String = when (this) {
    RawrMetering.Matrix -> "MATRIX"
    RawrMetering.CenterWeighted -> "CENTRE"
    RawrMetering.Average -> "AVG"
    RawrMetering.Highlight -> "HIGH"
    RawrMetering.Spot -> "SPOT"
}

internal const val HELP_METERING =
    "Metering: how Rawr AE reads the scene. Matrix weighs the whole frame, Centre favours the middle, " +
        "Avg is a plain average, High protects the highlights. Tap the viewfinder for spot."
internal const val HELP_AE =
    "Auto exposure: RAWR solves exposure in the app (with its own metering); DEVICE uses the phone's Camera2 AE."
internal const val HELP_HL =
    "Highlight reconstruction: rebuilds clipped highlights. PROP spreads colour from unclipped neighbours, " +
        "OPP estimates the clipped channel from the others. Tap to choose OFF / PROP / OPP; " +
        "OPP shows THR (where clipping starts) and CMP (highlight compression)."
internal const val HELP_HL_MODE =
    "Highlight mode: OFF, PROP (propagation from neighbours) or OPP (opposed channels). " +
        "OPP adds THR (where clipping starts) and CMP (highlight compression)."

/** Tabs of the viewfinder top sheet, in order. LENS is photo only; VF follows the "eye controls" setting. */
/** Rawr 17U fork: the focus peaking sensitivity id, mirrored from the settings for the MONITOR tab's chip. */
internal object PeakingLevelState {
    var id by mutableStateOf("peaking.normal")
}

internal enum class QuickSheetTab(val label: String) {
    Exposure("EXPOSURE"), Highlights("HIGHL"), Detail("DETAIL"), Lens("LENS"), Monitor("MONITOR"), Scopes("SCOPES"), Vf("VF")
}

/**
 * Rawr 17U fork: the viewfinder top sheet. One card docked at the top of the viewfinder, styled like the FILM and
 * LOOK sheets: a row of tabs (✕ first) and one row of chips for the tab. It holds what the swipe-down quick panel
 * and the eye (MONITORING / VF CONTROLS) panels held: EXPO (AE, MTR, SHUT, RESET), HIGHL (HL, THR, CMP),
 * DETAIL (SHARP, NR), LENS (FR, OWN MF, OWN LOOK), MONITOR (overlays), SCOPES and VF. A swipe down from the top third
 * of the viewfinder opens it on the last tab, the eye button on MONITOR; ✕, a swipe up or a tap outside close it.
 */
@Composable
internal fun ViewfinderQuickPanel(
    quick: ViewfinderQuickState,
    spotActive: Boolean,
    onEvent: (CaptureQuickEvent) -> Unit,
    state: com.rawr.camera.model.CaptureUiState,
    dispatch: com.rawr.camera.architecture.CaptureDispatch,
    tab: QuickSheetTab,
    onTab: (QuickSheetTab) -> Unit,
    onClose: () -> Unit,
    modifier: Modifier = Modifier
) {
    val enabled = !quick.locked
    val highlight = quick.highlight
    val gap = CaptureDimens.ControlGap
    // The room the sheet gives its row of keys (0: not measured yet).
    var rowRoomPx by remember { mutableStateOf(0) }
    val chipWidth = sheetKeyWidth(with(androidx.compose.ui.platform.LocalDensity.current) { rowRoomPx.toDp() }, gap)
    // Rawr 17U fork: what has a key of its own on this screen is not here too (DockLayout.hasKey).
    val nightOn by com.rawr.camera.night.NightSettings.modeOn.collectAsState()
    val meterKey = DockLayout.hasKey("meter", quick.isVideo, nightOn)
    val tabs = QuickSheetTab.entries.filter {
        // HIGHL and DETAIL are in the strip a swipe up opens (TuneStrip.kt), in one place only.
        ((it != QuickSheetTab.Highlights && it != QuickSheetTab.Detail) || !DockLayout.active) &&
        (it != QuickSheetTab.Lens || !quick.isVideo) && (it != QuickSheetTab.Vf || quick.eyeControls)
    }
    val shown = if (tab in tabs) tab else tabs.first()
    androidx.compose.foundation.layout.Column(
        modifier
            .flatSheet(androidx.compose.foundation.shape.RoundedCornerShape(14.dp), Color.Black.copy(alpha = .66f))
            .pointerInput(Unit) { detectTapGestures(onTap = {}) }  // taps inside never focus the viewfinder
            .testTag("quick_sheet")
            .padding(8.dp),
        verticalArrangement = androidx.compose.foundation.layout.Arrangement.spacedBy(7.dp)
    ) {
        // The chosen tab is scrolled into view (the eye opens on MONITOR, past the first tabs).
        val tabScroll = rememberScrollState()
        var shownTabX by remember { mutableStateOf(-1) }
        var tabsViewport by remember { mutableStateOf(0) }
        val tabMarginPx = with(androidx.compose.ui.platform.LocalDensity.current) { 40.dp.roundToPx() }
        // Scrolled only as far as needed for the chosen tab's end to show (it scrolled the ✕ half out when the tab
        // already fitted).
        androidx.compose.runtime.LaunchedEffect(shown, shownTabX, tabsViewport) {
            if (shownTabX >= 0 && tabsViewport > 0) tabScroll.animateScrollTo((shownTabX + tabMarginPx * 2 - tabsViewport).coerceAtLeast(0))
        }
        // The ✕ stays put; the tabs beside it, with less room at their sides, fit whole on the phone held upright
        // (VF was cut at the edge: Paulo, Dec 26) and still scroll where a language's names are longer.
        androidx.compose.foundation.layout.Row(
            horizontalArrangement = androidx.compose.foundation.layout.Arrangement.spacedBy(5.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
        SheetTabChip("✕", active = false, tag = "quick_sheet_close", onClick = onClose)
        androidx.compose.foundation.layout.Row(
            Modifier.onSizeChanged { tabsViewport = it.width }.horizontalScroll(tabScroll),
            horizontalArrangement = androidx.compose.foundation.layout.Arrangement.spacedBy(5.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            tabs.forEach { t ->
                SheetTabChip(
                    t.label,
                    active = t == shown,
                    tag = "quick_sheet_tab_${t.name.lowercase()}",
                    side = 6.dp,
                    modifier = if (t == shown) Modifier.onGloballyPositioned { shownTabX = it.positionInParent().x.toInt() } else Modifier
                ) { onTab(t) }
            }
        }
        }
        androidx.compose.runtime.key(shown) {
            val list = remember { SheetList() }
            val open = list.open
            if (open != null) SheetListRow(open, gap) { list.open = null }
            else androidx.compose.runtime.CompositionLocalProvider(LocalSheetList provides list) { androidx.compose.foundation.layout.Row(
                Modifier.layout { measurable, constraints ->
                    if (constraints.hasBoundedWidth) rowRoomPx = constraints.maxWidth
                    val placed = measurable.measure(constraints)
                    layout(placed.width, placed.height) { placed.place(0, 0) }
                }.horizontalScroll(rememberScrollState()),
                horizontalArrangement = androidx.compose.foundation.layout.Arrangement.spacedBy(gap)
            ) {
                when (shown) {
                    QuickSheetTab.Exposure -> {
                        RailChip(
                            value = if (quick.rawrAeEnabled) "RAWR" else "DEVICE",
                            label = "AUTO EXPOSURE",
                            active = quick.rawrAeEnabled,
                            enabled = enabled,
                            description = "Auto exposure ${if (quick.rawrAeEnabled) "Rawr" else "Device"}. Tap to switch.",
                            tag = CaptureTestTags.RAIL_AE,
                            width = chipWidth,
                            help = HELP_AE
                        ) { onEvent(CaptureQuickEvent.ToggleRawrAe) }
                        // MTR depends on Rawr AE: dimmed and inert with Device AE, but it never moves.
                        val next = RawrMetering.entries[(quick.metering.ordinal + 1) % RawrMetering.entries.size]
                        if (!meterKey) RailChip(
                            value = if (spotActive) "SPOT" else quick.metering.railLabel(),
                            label = "METERING",
                            active = spotActive && quick.rawrAeEnabled,
                            enabled = enabled && quick.rawrAeEnabled,
                            description = if (quick.rawrAeEnabled) "Metering ${quick.metering.label}" +
                                (if (spotActive) ", overridden by spot" else "") + ". Tap to choose."
                            else "Metering applies to Rawr AE only.",
                            tag = CaptureTestTags.RAIL_METERING,
                            choices = {
                        RawrMetering.entries.map { m ->
                            ChoiceItem(m.railLabel(), "", m == quick.metering, "metering_${m.name}") { onEvent(CaptureQuickEvent.SetMetering(m)) }
                        }
                    },
                            width = chipWidth,
                            help = HELP_METERING,
                            onDoubleClick = { onEvent(CaptureQuickEvent.SetMetering(RawrMetering.Matrix)) }
                        ) { onEvent(CaptureQuickEvent.SetMetering(next)) }
                        // SHUT: Rawr AE's slowest auto shutter (photo); dimmed with Device AE or in video.
                        val shutEnabled = enabled && quick.rawrAeEnabled && !quick.isVideo
                        val nextShutter = RawrMaxShutter.entries[(quick.maxShutter.ordinal + 1) % RawrMaxShutter.entries.size]
                        RailChip(
                            value = quick.maxShutter.railLabel(),
                            label = "SLOWEST SHUTTER",
                            active = quick.maxShutter != RawrMaxShutter.Auto && shutEnabled,
                            enabled = shutEnabled,
                            description = "Slowest auto shutter ${quick.maxShutter.label}. Tap to choose.",
                            tag = "quick_panel_max_shutter",
                            choices = {
                                RawrMaxShutter.entries.map { s ->
                                    ChoiceItem(s.railLabel(), "", s == quick.maxShutter, "max_shutter_${s.name}") { onEvent(CaptureQuickEvent.SetMaxShutter(s)) }
                                }
                            },
                            width = chipWidth,
                            help = HELP_SHUT,
                            onDoubleClick = { onEvent(CaptureQuickEvent.SetMaxShutter(RawrMaxShutter.Auto)) }
                        ) { onEvent(CaptureQuickEvent.SetMaxShutter(nextShutter)) }
                        val maxFrames = if (quick.frameLimit > 0) quick.frameLimit else 100
                        val defaultFrames = com.rawr.camera.settings.model.MultiframeTuning().maxFrames.coerceIn(1, maxFrames)
                        ResetChip(
                            lensId = quick.lensId.orEmpty(),
                            enabled = enabled,
                            width = chipWidth,
                            onEvent = onEvent,
                            resetFrames = if (quick.multiframeEnabled && !quick.isVideo) defaultFrames else null
                        )
                    }
                    QuickSheetTab.Highlights -> {
                        val nextMode = HighlightQuickMode.entries[(highlight.mode.ordinal + 1) % HighlightQuickMode.entries.size]
                        RailChip(
                            value = highlight.mode.railLabel(),
                            label = "HL",
                            active = highlight.mode != HighlightQuickMode.Off,
                            enabled = enabled,
                            description = "Highlight reconstruction ${highlight.mode.name}. Tap to choose.",
                            tag = CaptureTestTags.RAIL_HIGHLIGHT,
                            choices = {
                                HighlightQuickMode.entries.map { m ->
                                    ChoiceItem(m.railLabel(), "", m == highlight.mode, "hl_mode_${m.name}") { onEvent(CaptureQuickEvent.SetHighlightMode(m)) }
                                }
                            },
                            width = chipWidth,
                            help = HELP_HL
                        ) { onEvent(CaptureQuickEvent.SetHighlightMode(nextMode)) }
                        val opp = enabled && highlight.mode == HighlightQuickMode.Opposed
                        StripNumericItem(
                            key = "panel_highlight_threshold",
                            shortLabel = "THR",
                            value = highlight.threshold,
                            display = "%.2f".format(java.util.Locale.US, highlight.threshold),
                            isDefault = highlight.threshold == HIGHLIGHT_THRESHOLD_DEFAULT,
                            defaultValue = HIGHLIGHT_THRESHOLD_DEFAULT,
                            min = .5f, max = 2f, step = .05f, decimals = 2,
                            onScrub = { if (opp) onEvent(CaptureQuickEvent.SetHighlightThreshold(it)) },
                            onReset = { if (opp) onEvent(CaptureQuickEvent.SetHighlightThreshold(HIGHLIGHT_THRESHOLD_DEFAULT)) },
                            modifier = Modifier.width(chipWidth).alpha(if (opp) 1f else .35f),
                            testTag = CaptureTestTags.RAIL_HIGHLIGHT_THRESHOLD,
                            help = HELP_THR
                        )
                        StripNumericItem(
                            key = "panel_highlight_compression",
                            shortLabel = "CMP",
                            value = highlight.compression,
                            display = highlight.compression.toInt().toString(),
                            isDefault = highlight.compression == highlight.compressionDefault,
                            defaultValue = highlight.compressionDefault,
                            min = 0f, max = 300f, step = 5f, decimals = 0,
                            onScrub = { if (opp) onEvent(CaptureQuickEvent.SetHighlightCompression(it)) },
                            onReset = { if (opp) onEvent(CaptureQuickEvent.SetHighlightCompression(highlight.compressionDefault)) },
                            modifier = Modifier.width(chipWidth).alpha(if (opp) 1f else .35f),
                            testTag = CaptureTestTags.RAIL_HIGHLIGHT_COMPRESSION,
                            help = HELP_CMP
                        )
                    }
                    QuickSheetTab.Detail -> {
                        if (!quick.isVideo) {
                            RailChip(
                                value = if (quick.sharpeningEnabled) quick.sharpeningLevel.railLabel() else "OFF",
                                label = "SHARP",
                                active = quick.sharpeningEnabled,
                                enabled = enabled,
                                description = "Sharpening ${if (quick.sharpeningEnabled) quick.sharpeningLevel.label else "off"}. Tap to choose.",
                                tag = "quick_panel_sharpening",
                                width = chipWidth,
                                help = HELP_SHARP,
                                choices = { sharpeningChoices(quick, onEvent) }
                            ) {}
                        }
                        RailChip(
                            value = if (quick.denoiseEnabled) "ON" else "OFF",
                            label = "NR",
                            active = quick.denoiseEnabled,
                            enabled = enabled,
                            description = "Noise reduction ${if (quick.denoiseEnabled) "on" else "off"}. Tap to switch.",
                            tag = "quick_panel_denoise",
                            width = chipWidth,
                            help = HELP_NR
                        ) { onEvent(CaptureQuickEvent.ToggleDenoise) }
                    }
                    QuickSheetTab.Lens -> {
                        // Frames for the lens in use, capped by its profile limit (a 1-frame lens has nothing to pick).
                        val maxFrames = if (quick.frameLimit > 0) quick.frameLimit else 100
                        val framesEnabled = enabled && quick.multiframeEnabled && maxFrames > 1
                        val frames = quick.frames.coerceIn(1, maxFrames)
                        val defaultFrames = com.rawr.camera.settings.model.MultiframeTuning().maxFrames.coerceIn(1, maxFrames)
                        FrameStepper(
                            frames = frames,
                            min = 1,
                            max = maxFrames,
                            enabled = framesEnabled,
                            width = chipWidth,
                            onChange = { onEvent(CaptureQuickEvent.SetMultiframeFrames(it)) },
                            onReset = { onEvent(CaptureQuickEvent.SetMultiframeFrames(defaultFrames)) }
                        )
                        RailChip(
                            value = if (quick.ownMultiframe) "ON" else "OFF",
                            label = "OWN MF",
                            active = quick.ownMultiframe,
                            enabled = enabled && quick.multiframeEnabled,
                            description = "Own multiframe settings for this lens: ${if (quick.ownMultiframe) "on" else "off"}. Tap to switch.",
                            tag = "quick_panel_own_mf",
                            width = chipWidth,
                            help = HELP_OWN_MF
                        ) { onEvent(CaptureQuickEvent.ToggleOwnMultiframe) }
                        RailChip(
                            value = if (quick.ownLook) "ON" else "OFF",
                            label = "OWN LOOK",
                            active = quick.ownLook,
                            enabled = enabled,
                            description = "Own look for this lens: ${if (quick.ownLook) "on" else "off"}. Tap to switch.",
                            tag = "quick_panel_own_look",
                            width = chipWidth,
                            help = HELP_OWN_LOOK
                        ) { onEvent(CaptureQuickEvent.ToggleOwnLook) }
                    }
                    QuickSheetTab.Monitor -> {
                        // Same actions as Ed's MONITORING panel (MonitorPanel.kt), as chips.
                        // Rawr 17U fork: PEAKING has three states - OFF, FOCUS (while focusing, as before), ALWAYS.
                        run {
                            val peaking = com.rawr.camera.model.OverlayMode.Peaking in state.armedOverlays
                            val always = peaking && com.rawr.camera.model.OverlayMode.PeakingAlways in state.armedOverlays
                            val value = if (always) "ALWAYS" else if (peaking) "FOCUS" else "OFF"
                            RailChip(
                                value = value,
                                label = "PEAKING",
                                active = peaking,
                                enabled = true,
                                description = "Peaking $value. Tap to choose.",
                                tag = CaptureTestTags.monitorArm("peaking"),
                                width = chipWidth,
                                help = HELP_PEAKING,
                                choices = { peakingChoices(state, dispatch) }
                            ) {}
                            // Sensitivity, the same setting as Settings > Display (as in apos-fandango's rawr-xiaomi14u 55584558).
                            val levels = listOf("peaking.low" to "LOW", "peaking.normal" to "NORMAL", "peaking.high" to "HIGH")
                            val level = levels.indexOfFirst { it.first == PeakingLevelState.id }.coerceAtLeast(0)
                            RailChip(
                                value = levels[level].second,
                                label = "PEAKING LEVEL",
                                active = peaking,
                                enabled = true,
                                description = "Peaking sensitivity ${levels[level].second}. Tap to choose.",
                                tag = CaptureTestTags.monitorArm("peaking_level"),
                                choices = {
                                    levels.mapIndexed { i, l ->
                                        ChoiceItem(l.second, "", i == level, "peaking_level_$i") { onEvent(CaptureQuickEvent.SetPeakingSensitivity(l.first)) }
                                    }
                                },
                                width = chipWidth,
                                help = HELP_PEAK_LEVEL
                            ) { onEvent(CaptureQuickEvent.SetPeakingSensitivity(levels[(level + 1) % levels.size].first)) }
                        }
                        listOf(
                            Triple("RAW HIGHLIGHTS", com.rawr.camera.model.OverlayMode.RawHighlights, HELP_RAW_HL),
                            Triple("SHADOWS", com.rawr.camera.model.OverlayMode.TonemapShadows, HELP_TONEMAP_S)
                        ).forEach { (label, overlay, help) ->
                            val on = overlay in state.armedOverlays
                            RailChip(
                                value = if (on) "ON" else "OFF",
                                label = label,
                                active = on,
                                enabled = true,
                                description = "$label overlay ${if (on) "armed" else "off"}. Tap to switch.",
                                tag = CaptureTestTags.monitorArm(overlay.name.lowercase()),
                                width = chipWidth,
                                help = help
                            ) { dispatch(com.rawr.camera.architecture.ToggleOverlayArmed(overlay)) }
                        }
                        RailChip(
                            value = if (state.falseColorManual) "ON" else "OFF",
                            label = "FALSE COLOUR",
                            active = state.falseColorManual,
                            enabled = true,
                            description = "False colour ${if (state.falseColorManual) "on" else "off"}. Tap to switch.",
                            tag = CaptureTestTags.monitorArm("false_color"),
                            width = chipWidth,
                            help = HELP_FALSE_COLOR
                        ) { dispatch(com.rawr.camera.architecture.ToggleFalseColor) }
                    }
                    QuickSheetTab.Scopes -> {
                        val waveOn = com.rawr.camera.model.ScopeType.Waveform in state.activeScopes
                        val wave = if (waveOn) state.waveformMode.keyLabel() else "OFF"
                        RailChip(
                            value = wave,
                            label = "WAVEFORM",
                            active = waveOn,
                            enabled = true,
                            description = "Waveform $wave. Tap to choose.",
                            tag = CaptureTestTags.scope(com.rawr.camera.model.ScopeType.Waveform.name),
                            width = chipWidth,
                            help = HELP_SCOPES,
                            choices = { scopeChoices(state, dispatch) }
                        ) {}
                        ScopeChip(com.rawr.camera.model.ScopeType.Vectorscope, "VECTORSCOPE", chipWidth, state, dispatch)
                    }
                    QuickSheetTab.Vf -> {
                        listOf(
                            Triple(com.rawr.camera.settings.model.VfControl.Exposure, "EXPO", quick.showExposure),
                            Triple(com.rawr.camera.settings.model.VfControl.InfoBar, "INFO", quick.showInfoBar)
                        ).forEach { (control, label, on) ->
                            RailChip(
                                value = if (on) "SHOW" else "HIDE",
                                label = label,
                                active = on,
                                enabled = true,
                                description = "$label controls ${if (on) "shown" else "hidden"}. Tap to switch.",
                                tag = "vf_controls_${control.name.lowercase()}",
                                width = chipWidth,
                                help = HELP_VF
                            ) { onEvent(CaptureQuickEvent.SetVfControlVisible(control, !on)) }
                        }
                        val groupings = com.rawr.camera.settings.model.LensBarGrouping.entries
                        val nextGrouping = groupings[(quick.lensBarGrouping.ordinal + 1) % groupings.size]
                        RailChip(
                            value = when (quick.lensBarGrouping) {
                                com.rawr.camera.settings.model.LensBarGrouping.Auto -> "AUTO"
                                com.rawr.camera.settings.model.LensBarGrouping.Grouped -> "GROUPED"
                                com.rawr.camera.settings.model.LensBarGrouping.Flat -> "ALL"
                            },
                            label = "LENS BAR",
                            active = false,
                            enabled = true,
                            description = "Lens bar ${quick.lensBarGrouping.name}. Tap to choose.",
                            tag = "lens_bar_grouping_cycle",
                            choices = {
                                groupings.map { g ->
                                    ChoiceItem(when (g) {
                                        com.rawr.camera.settings.model.LensBarGrouping.Auto -> "AUTO"
                                        com.rawr.camera.settings.model.LensBarGrouping.Grouped -> "GROUPED"
                                        com.rawr.camera.settings.model.LensBarGrouping.Flat -> "ALL"
                                    }, "", g == quick.lensBarGrouping, "lens_bar_grouping_${g.name}") { onEvent(CaptureQuickEvent.SetLensBarGrouping(g)) }
                                }
                            },
                            width = chipWidth,
                            help = HELP_VF
                        ) { onEvent(CaptureQuickEvent.SetLensBarGrouping(nextGrouping)) }
                        val sizes = com.rawr.camera.settings.model.LensBarSize.entries
                        val nextSize = sizes[(quick.lensBarSize.ordinal + 1) % sizes.size]
                        RailChip(
                            value = quick.lensBarSize.label.uppercase(),
                            label = "BUTTON SIZE",
                            active = false,
                            enabled = true,
                            description = "Lens button size ${quick.lensBarSize.label}. Tap to choose.",
                            tag = "lens_bar_size_cycle",
                            choices = {
                                sizes.map { s ->
                                    ChoiceItem(s.label.uppercase(), "", s == quick.lensBarSize, "lens_bar_size_${s.name}") { onEvent(CaptureQuickEvent.SetLensBarSize(s)) }
                                }
                            },
                            width = chipWidth,
                            help = HELP_VF
                        ) { onEvent(CaptureQuickEvent.SetLensBarSize(nextSize)) }
                    }
                }
            } }
        }
    }
}

/** The open list of a chip: back, then its values; a pick goes back to the chips. */
@Composable
internal fun SheetListRow(open: SheetList.Open, gap: Dp, height: Dp = StripDimens.ParamRowHeight, onBack: () -> Unit) {
    val haptics = LocalCaptureHaptics.current
    val showHelp = rememberControlHelp()
    val items = open.items()
    val scrolls = items.size > 5
    @Composable
    fun tile(value: String, label: String, active: Boolean, tag: String, modifier: Modifier, onClick: () -> Unit) = Box(
        modifier.height(height).testTag(tag).viewfinderChip(active = active)
            .captureCombinedClickable(shape = CaptureTextRippleShape, role = Role.Button, onLongClickLabel = "Explain",
                onLongClick = { showHelp(open.help) }) { haptics.selection(); onClick() },
        contentAlignment = Alignment.Center
    ) {
        val color = if (active) CaptureColors.AccentSoft else Color.White.copy(alpha = .95f)
        // A value alone sits in the middle of its key (over an empty second line it sat high).
        if (label.isEmpty()) Text(value, color = color, fontFamily = CaptureMono, fontWeight = FontWeight.SemiBold, fontSize = 11.sp,
            maxLines = 1, softWrap = false, style = ViewfinderTextStyle, modifier = Modifier.padding(horizontal = 5.dp).marqueeIfLong())
        else StripTwoLineItem(valueText = value, valueColor = color, labelText = label, rolls = true)
    }
    androidx.compose.foundation.layout.Row(
        if (scrolls) Modifier.horizontalScroll(rememberScrollState()) else Modifier.fillMaxWidth(),
        horizontalArrangement = androidx.compose.foundation.layout.Arrangement.spacedBy(gap)
    ) {
        tile("\u2039", open.title, false, "quick_sheet_back", Modifier.width(if (tr(open.title).length > 8) 76.dp else 58.dp), onBack)
        items.forEach { i ->
            tile(i.value, i.name, i.selected, i.tag, if (scrolls) Modifier.width(62.dp) else Modifier.weight(1f)) { i.pick(); onBack() }
        }
    }
}

@Composable
private fun ScopeChip(
    scope: com.rawr.camera.model.ScopeType,
    label: String,
    width: Dp,
    state: com.rawr.camera.model.CaptureUiState,
    dispatch: com.rawr.camera.architecture.CaptureDispatch
) {
    val on = scope in state.activeScopes
    RailChip(
        value = if (on) "ON" else "OFF",
        label = label,
        active = on,
        enabled = true,
        description = "$label scope ${if (on) "on" else "off"}. Tap to switch.",
        tag = CaptureTestTags.scope(scope.name),
        width = width,
        help = HELP_SCOPES
    ) { dispatch(com.rawr.camera.architecture.ToggleScope(scope)) }
}

/** The width of the sheet's keys: 72 dp, or a little less where that lets five of them (MONITOR) show whole in [room]. */
internal fun sheetKeyWidth(room: Dp, gap: Dp): Dp {
    val five = (room - gap * 4) / 5
    return if (five >= 64.dp && five < 72.dp) five else 72.dp
}

/** A tab of the top sheet, in the LOOK sheet's chip style. */
@Composable
internal fun SheetTabChip(text: String, active: Boolean, tag: String, modifier: Modifier = Modifier, side: Dp = 8.dp, onClick: () -> Unit) {
    val haptics = LocalCaptureHaptics.current
    Box(
        modifier
            .height(26.dp)
            .viewfinderChip(active = active)
            .captureClickable(shape = CaptureTextRippleShape, role = Role.Tab) {
                haptics.selection()
                onClick()
            }
            .padding(horizontal = if (text == "✕") 10.dp else side)
            .testTag(tag),
        contentAlignment = Alignment.Center
    ) {
        Text(
            tr(text),
            color = if (active) CaptureColors.Accent else Color.White.copy(alpha = .8f),
            fontFamily = CaptureMono,
            fontWeight = FontWeight.SemiBold,
            fontSize = if (text == "✕") 11.sp else 10.sp,
            maxLines = 1,
            style = ViewfinderTextStyle
        )
    }
}

/** RESET's two actions: a tap puts this camera back to automatic (UNDO on the card), a long press offers every camera. */
internal class LensReset(val lens: String, val tap: () -> Unit, val hold: () -> Unit)

@Composable
internal fun rememberLensReset(lensId: String, onEvent: (CaptureQuickEvent) -> Unit, resetFrames: Int?): LensReset {
    val haptics = LocalCaptureHaptics.current
    val showAction = rememberControlHelpAction()
    val lens = lensId.substringBefore(' ').ifEmpty { "This lens" }
    val undo = { what: String ->
        showAction("Reset: $what back to Auto (exposure, ISO, shutter, EV, WB, focus).", "UNDO") {
            onEvent(CaptureQuickEvent.UndoCameraControlsReset)
        }
    }
    return LensReset(lens, tap = {
        onEvent(CaptureQuickEvent.ResetCameraControls(allCameras = false))
        resetFrames?.let { onEvent(CaptureQuickEvent.SetMultiframeFrames(it)) }
        undo(lens)
    }, hold = {
        haptics.longPress()
        showAction(HELP_RESET, "RESET ALL CAMERAS") {
            onEvent(CaptureQuickEvent.ResetCameraControls(allCameras = true))
            undo("every camera")
        }
    })
}

/** RESET: this camera back to automatic (UNDO on the card); long-press offers RESET ALL CAMERAS. */
@Composable
private fun ResetChip(
    lensId: String,
    enabled: Boolean,
    width: Dp,
    onEvent: (CaptureQuickEvent) -> Unit,
    resetFrames: Int? = null
) {
    val haptics = LocalCaptureHaptics.current
    val reset = rememberLensReset(lensId, onEvent, resetFrames)
    val lens = reset.lens
    Box(
        Modifier
            .width(width)
            .height(StripDimens.ParamRowHeight)
            .alpha(if (enabled) 1f else .35f)
            .background(Color.Transparent)
            .viewfinderChip()
            .testTag("quick_panel_reset")
            .captureCombinedClickable(
                shape = CaptureTextRippleShape,
                enabled = enabled,
                role = Role.Button,
                onLongClickLabel = "Reset all cameras",
                onLongClick = reset.hold
            ) { haptics.selection(); reset.tap() }
            .semantics { contentDescription = "Reset $lens exposure, white balance and focus to automatic" },
        contentAlignment = Alignment.Center
    ) {
        StripTwoLineItem(valueText = "↺ RESET", valueColor = CaptureColors.AccentSoft, labelText = "$lens → AUTO")
    }
}

/** FR: frames with − / + taps (long-press: help). */
@Composable
private fun FrameStepper(
    frames: Int,
    min: Int,
    max: Int,
    enabled: Boolean,
    width: Dp,
    onChange: (Int) -> Unit,
    onReset: () -> Unit = {}
) {
    val haptics = LocalCaptureHaptics.current
    val showHelp = rememberControlHelp()
    androidx.compose.foundation.layout.Row(
        Modifier
            .width(width)
            .height(StripDimens.ParamRowHeight)
            .alpha(if (enabled) 1f else .35f)
            .viewfinderChip()
            .testTag("quick_panel_frames")
            .semantics { contentDescription = "Frames $frames. Use minus and plus to change." },
        verticalAlignment = Alignment.CenterVertically
    ) {
        @Composable
        fun StepButton(symbol: String, target: Int) {
            androidx.compose.foundation.layout.Box(
                Modifier
                    .width(22.dp)
                    .fillMaxHeight()
                    .captureCombinedClickable(
                        shape = CaptureTextRippleShape,
                        enabled = enabled && target in min..max && target != frames,
                        role = Role.Button,
                        onLongClickLabel = "Explain",
                        onLongClick = { showHelp(HELP_FRAMES) }
                    ) {
                        haptics.selection()
                        onChange(target)
                    },
                contentAlignment = Alignment.Center
            ) {
                Text(symbol, color = Color.White.copy(alpha = .9f), fontSize = 16.sp, style = ViewfinderTextStyle)
            }
        }
        StepButton("−", frames - 1)
        androidx.compose.foundation.layout.Box(
            Modifier.weight(1f).fillMaxHeight()
                .captureCombinedClickable(
                    shape = CaptureTextRippleShape,
                    onLongClickLabel = "Explain",
                    onLongClick = { showHelp(HELP_FRAMES) },
                    onDoubleClick = {
                        if (enabled) {
                            haptics.selection()
                            onReset()
                        }
                    }
                ) {},
            contentAlignment = Alignment.Center
        ) {
            StripTwoLineItem(valueText = frames.toString(), valueColor = Color.White.copy(alpha = .95f), labelText = "FR")
        }
        StepButton("+", frames + 1)
    }
}

internal const val HELP_PEAKING =
    "Peaking: outlines what is in focus. FOCUS shows it while you focus; ALWAYS keeps it on, also in auto focus, to see what the camera is focusing on."
internal const val HELP_PEAK_LEVEL =
    "Peaking sensitivity: LOW outlines only the sharpest edges, HIGH outlines more. Same setting as Settings > Display."
internal const val HELP_RAW_HL =
    "Raw highlights: marks the areas clipped in the RAW, before any tone mapping."
internal const val HELP_TONEMAP_S =
    "Tonemap shadows: marks where the tone mapping crushes the shadows."
internal const val HELP_FALSE_COLOR =
    "False colour: paints the image by exposure level, to judge exposure at a glance."
internal const val HELP_SCOPES =
    "Scopes: waveform and vectorscope in the corner of the viewfinder. WAVEFORM picks luma, RGB or parade."
internal const val HELP_VF =
    "Viewfinder controls: which control groups show (EXPO, INFO), the lens bar layout and its button size. " +
        "Also in Settings > Display."
internal const val HELP_OWN_MF =
    "Own multiframe: ON gives this lens its own merge settings and frame count (FR then changes only this " +
        "lens); OFF uses the shared ones. FR is capped by the lens limit (200 MP: 3)."
internal const val HELP_RESET =
    "Reset: tap puts this camera back to Auto - exposure mode, ISO, shutter, EV, WB and focus - and the row's MTR " +
        "to Matrix and SHUT to Auto. Other cameras keep what they had. Every camera reopens as you left it, even " +
        "after closing the app."
internal const val HELP_SHUT =
    "Shutter: the slowest shutter Rawr AE picks before raising ISO. AUTO uses 1/15 s (OIS keeps it sharp); " +
        "faster limits freeze motion at higher ISO. Needs Rawr AE."
internal const val HELP_SHARP =
    "Sharpening: capture sharpening applied to photos (JPEG). OFF, LOW, MED, SHARP or MAX; tap to choose."
internal const val HELP_NR =
    "Noise reduction: wavelet denoise for the current mode (photo or video). Strength and detail are in Settings."
internal const val HELP_OWN_LOOK =
    "Own look: ON keeps a separate profile, tone, AgX choice and film look for this lens (it starts from the " +
        "current look); OFF returns the lens to the shared look."
internal const val HELP_THR =
    "Threshold: how bright a pixel must be before highlight reconstruction treats it as clipped. Lower catches " +
        "more of the highlights; 1.00 is the sensor clip point. Drag up/down; double-tap resets. Active with OPP."
internal const val HELP_CMP =
    "Compression: how strongly rebuilt highlights are rolled off into white. Higher keeps more highlight " +
        "detail but flatter. Drag up/down; double-tap resets. Active with OPP."
internal const val HELP_FRAMES =
    "Frames merged per multiframe photo on this lens, capped by the lens limit (200 MP: 3). With OWN MF on the " +
        "count is this lens's own; off, it is shared by the lenses without their own settings. Double-tap: default."
