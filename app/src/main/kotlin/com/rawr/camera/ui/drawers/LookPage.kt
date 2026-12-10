package com.rawr.camera.ui.drawers

import com.rawr.camera.architecture.CaptureDispatch
import com.rawr.camera.architecture.SetAgxControl
import com.rawr.camera.architecture.SetRenderExposureTenths
import com.rawr.camera.model.AGX_STRIP_EXPOSURE_KEY
import com.rawr.camera.settings.model.AgxCatalog
import com.rawr.camera.model.renderExposureTenthsOf
import androidx.compose.foundation.background
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.border
import androidx.compose.foundation.gestures.detectHorizontalDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.Close
import androidx.compose.material3.Icon
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.semantics.ProgressBarRangeInfo
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.disabled
import androidx.compose.ui.semantics.progressBarRangeInfo
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.semantics.setProgress
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.unit.dp
import com.rawr.camera.architecture.*
import com.rawr.camera.model.*
import com.rawr.camera.settings.model.FilmSimDiscreteField
import com.rawr.camera.settings.model.FilmSimFlag
import com.rawr.camera.settings.model.FilmSimNumericParameter
import kotlin.math.abs
import kotlin.math.roundToInt
import com.rawr.camera.ui.CaptureButton
import com.rawr.camera.ui.CaptureColors
import com.rawr.camera.ui.CaptureTestTags
import com.rawr.camera.ui.CaptureText
import com.rawr.camera.ui.LabelColor
import com.rawr.camera.ui.LocalCaptureHaptics
import com.rawr.camera.ui.MutedLabelColor
import com.rawr.camera.ui.PanelColor
import com.rawr.camera.ui.SelectionColor
import com.rawr.camera.ui.TileColor
import com.rawr.camera.ui.TileShape
import com.rawr.camera.ui.captureClickable
import com.rawr.camera.ui.captureCombinedClickable
import com.rawr.camera.ui.verticalSwipe
import com.rawr.camera.ui.viewfinder.renderExposureLabel

/** Where the drawer's controls come from: the film look, an AgX profile, or the plain tone-mapping profile. */
private class LookSource(
    val title: String,
    val choices: List<LookChoice>,
    val quick: FilmSimQuickState?,
    val message: String?,
    val enabled: Boolean,
    val scrub: (key: String, value: Float) -> Unit,
    val reset: (key: String) -> Unit,
    val scrubDiscrete: (key: String, index: Int) -> Unit,
    val setFlag: (key: String, enabled: Boolean) -> Unit,
    val finished: (key: String) -> Unit
)

private class LookChoice(val id: String, val label: String, val selected: Boolean, val onSelect: () -> Unit)

/**
 * The Look page: the render look editor. By default it is the whole bottom drawer, opened by swiping up on the
 * viewfinder, and takes the place of the shutter controls (same height). One layout serves every look: the header names it, tabs pick a section, chips pick a
 * subsection, and cards edit the items. Film and AgX bring their own sections; the plain profile gets the tone
 * sliders. No scrim, so the preview stays unobstructed while a look is adjusted.
 */
@Composable
internal fun LookControls(
    state: CaptureUiState,
    dispatch: CaptureDispatch,
    renderProfiles: RenderProfileQuickState,
    onSelectRenderProfile: (RenderProfileSelection) -> Unit,
    filmQuick: FilmSimQuickState?,
    onFilmEvent: (CaptureFilmEvent) -> Unit,
    videoMode: Boolean,
    onCompare: (Boolean) -> Unit,
    onClose: () -> Unit,
    modifier: Modifier,
    /** Inside a drawer with other pages: the drawer owns the panel, the close button and the swipe. */
    embedded: Boolean = false
) {
    val sent = remember { mutableMapOf<String, Float>() }
    // Gesture handlers outlive recompositions, so the callbacks below read the live state, never a captured copy.
    val live by rememberUpdatedState(state)
    val film = filmQuick.takeIf { state.filmSimEnabled && !videoMode }
    val profileChoices = renderProfiles.options.map { option ->
        LookChoice(option.label, option.label.replace('_', ' '), option.id == renderProfiles.selectedId) { onSelectRenderProfile(option.id) }
    }
    val profileLabel = renderProfiles.options.firstOrNull { it.id == renderProfiles.selectedId }?.label ?: "RAWR NTRL"
    val agx = renderProfiles.agx
    val noop: (String) -> Unit = {}
    val source = when {
        film != null -> LookSource(
            title = film.activePresetName,
            choices = film.presets.map { preset ->
                LookChoice(preset.id, preset.label, preset.id == film.selectedPresetId) { onFilmEvent(CaptureFilmEvent.SelectPreset(preset.id)) }
            },
            quick = film, message = null, enabled = true,
            scrub = { key, value -> onFilmEvent(CaptureFilmEvent.ScrubNumeric(FilmSimNumericParameter.valueOf(key), value)) },
            reset = { key -> onFilmEvent(CaptureFilmEvent.ResetNumeric(FilmSimNumericParameter.valueOf(key))) },
            scrubDiscrete = { key, index -> onFilmEvent(CaptureFilmEvent.ScrubDiscrete(FilmSimDiscreteField.valueOf(key), index)) },
            setFlag = { key, on -> onFilmEvent(CaptureFilmEvent.SetFlag(FilmSimFlag.valueOf(key), on)) },
            finished = noop
        )
        renderProfiles.log -> LookSource(
            profileLabel, profileChoices, null, "LOG recording bypasses tone adjustments.", false,
            { _, _ -> }, noop, { _, _ -> }, { _, _ -> }, noop
        )
        agx != null -> LookSource(
            title = profileLabel, choices = profileChoices,
            quick = agxStripState(agx, state.renderExposureTenths, profileLabel), message = null,
            enabled = !renderProfiles.locked,
            scrub = { key, value -> dispatchAgx(dispatch, key, value) },
            reset = { key -> dispatchAgx(dispatch, key, null) },
            scrubDiscrete = { _, _ -> }, setFlag = { _, _ -> }, finished = noop
        )
        else -> LookSource(
            title = profileLabel, choices = profileChoices, quick = toneQuick(state, profileLabel), message = null,
            enabled = !renderProfiles.locked,
            scrub = { key, value ->
                val descriptor = TonemapCatalog.all.first { it.jsonKey == key }
                if (descriptor.param == null) {
                    val base = sent[key]?.let(::renderExposureTenthsOf) ?: live.renderExposureTenths
                    val target = renderExposureTenthsOf(value)
                    if (target != base) dispatch(ScrubRenderExposure(target - base))
                    sent[key] = target / 10f
                } else {
                    val base = sent[key]?.roundToInt() ?: TonemapCatalog.valueOf(live, descriptor.param)
                    val target = value.roundToInt()
                    if (target != base) dispatch(ScrubTone(descriptor.param, target - base))
                    sent[key] = target.toFloat()
                }
            },
            reset = { key ->
                sent.remove(key)
                val descriptor = TonemapCatalog.all.first { it.jsonKey == key }
                if (descriptor.param == null) {
                    if (live.renderExposureTenths != 0) dispatch(ScrubRenderExposure(-live.renderExposureTenths))
                } else {
                    val delta = descriptor.defaultValue.roundToInt() - TonemapCatalog.valueOf(live, descriptor.param)
                    if (delta != 0) dispatch(ScrubTone(descriptor.param, delta))
                }
            },
            scrubDiscrete = { _, _ -> }, setFlag = { _, _ -> }, finished = { key -> sent.remove(key) }
        )
    }
    LookDrawer(source, onCompare, onClose, embedded, modifier)
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun LookDrawer(source: LookSource, onCompare: (Boolean) -> Unit, onClose: () -> Unit, embedded: Boolean, modifier: Modifier) {
    // Never leave the preview on the compare view if the drawer goes away while it is held.
    DisposableEffect(Unit) { onDispose { onCompare(false) } }
    var choosing by remember { mutableStateOf(false) }
    val quick = source.quick
    val sections = quick?.sections.orEmpty()
    var sectionKey by remember(sections.map { it.key }) { mutableStateOf(sections.firstOrNull()?.key) }
    val section = sections.firstOrNull { it.key == sectionKey } ?: sections.firstOrNull()
    var subsectionKey by remember(section?.key) { mutableStateOf(section?.subsections?.firstOrNull()?.key) }
    val subsection = section?.subsections?.firstOrNull { it.key == subsectionKey } ?: section?.subsections?.firstOrNull()
    val changedParams = quick?.params?.values?.filter { !it.isDefault }.orEmpty()

    Column(
        modifier.testTag(CaptureTestTags.LOOK_DRAWER)
            .then(
                if (embedded) Modifier else Modifier.background(PanelColor, RoundedCornerShape(topStart = 14.dp, topEnd = 14.dp))
                    .pointerInput(Unit) { detectTapGestures(onTap = {}) }
                    .padding(horizontal = 12.dp)
            )
    ) {
        // Header: the look's name (tap to change it), Reset all while anything is off its default, and close.
        Row(
            Modifier.fillMaxWidth().height(48.dp).then(if (embedded) Modifier else Modifier.verticalSwipe(down = true, onSwipe = onClose)),
            verticalAlignment = Alignment.CenterVertically
        ) {
            CaptureButton(
                tag = CaptureTestTags.panelItem("look_title"),
                description = "Look ${source.title}. Tap to choose a look.",
                active = choosing,
                modifier = Modifier.height(36.dp).background(if (choosing) SelectionColor else TileColor, RoundedCornerShape(18.dp)),
                onClick = { choosing = !choosing }
            ) {
                Row(Modifier.padding(horizontal = 14.dp), verticalAlignment = Alignment.CenterVertically) {
                    CaptureText(source.title.replace('_', ' '), LabelColor, size = 13, emphasized = true)
                    if (changedParams.isNotEmpty()) Box(Modifier.padding(start = 7.dp).size(5.dp).background(CaptureColors.Accent, CircleShape))
                    CaptureText(if (choosing) "  ▴" else "  ▾", MutedLabelColor, size = 10)
                }
            }
            Spacer(Modifier.weight(1f))
            if (source.enabled && changedParams.isNotEmpty() && !choosing) {
                // Hold to see the preview with this look's defaults; release to get your edits back.
                var held by remember { mutableStateOf(false) }
                val haptics = LocalCaptureHaptics.current
                Box(
                    Modifier.size(36.dp)
                        .graphicsLayer { val scale = if (held) 1.12f else 1f; scaleX = scale; scaleY = scale }
                        .background(if (held) CaptureColors.Accent else TileColor, CircleShape)
                        .testTag(CaptureTestTags.panelItem("look_compare"))
                        .pointerInput(Unit) {
                            detectTapGestures(onPress = {
                                held = true
                                haptics.selection()
                                onCompare(true)
                                try { tryAwaitRelease() } finally {
                                    held = false
                                    haptics.selection()
                                    onCompare(false)
                                }
                            })
                        }
                        .semantics { contentDescription = "Hold to see the look without your changes" },
                    contentAlignment = Alignment.Center
                ) {
                    // Before/after glyph: a circle with its left half filled.
                    val ink = if (held) Color.Black else LabelColor
                    Canvas(Modifier.size(18.dp)) {
                        val stroke = 1.6.dp.toPx()
                        drawCircle(ink, radius = size.minDimension / 2f - stroke / 2f, style = Stroke(stroke))
                        drawArc(ink, startAngle = 90f, sweepAngle = 180f, useCenter = true)
                    }
                }
                Spacer(Modifier.width(8.dp))
                CaptureButton(
                    tag = CaptureTestTags.panelItem("look_reset_all"),
                    description = "Reset all to the look's defaults",
                    modifier = Modifier.height(36.dp),
                    onClick = { changedParams.forEach { source.reset(it.key) } }
                ) { CaptureText("Reset all", CaptureColors.Accent, modifier = Modifier.padding(horizontal = 12.dp)) }
            }
            if (!embedded) CaptureButton(
                tag = CaptureTestTags.panelItem("close_look"),
                description = "Close look controls",
                modifier = Modifier.size(48.dp),
                onClick = onClose
            ) { Icon(Icons.Outlined.Close, null, Modifier.size(19.dp), tint = LabelColor) }
        }
        Box(Modifier.fillMaxWidth().weight(1f)) {
            when {
                choosing -> Column(Modifier.fillMaxWidth().verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                    val indexed = source.choices.withIndex().toList()
                    val groups = indexed.groupBy { lookGroup(it.value.label) }
                    groups.forEach { (group, members) ->
                        if (groups.size > 1) CaptureText(group, MutedLabelColor, size = 10, modifier = Modifier.padding(start = 2.dp, top = 2.dp))
                        FlowRow(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(6.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                            members.forEach { (index, choice) ->
                                LookChip("look_pick_$index", choice.label, choice.selected, true) { choice.onSelect(); choosing = false }
                            }
                        }
                    }
                }
                quick == null || section == null -> CaptureText(
                    source.message ?: "This look has no adjustable controls.", MutedLabelColor,
                    modifier = Modifier.padding(start = 2.dp, top = 6.dp), maxLines = 2
                )
                else -> Column(Modifier.fillMaxWidth(), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    // One track, the open section lifted: reads as a set of choices and stays calm.
                    LazyRow(
                        Modifier.fillMaxWidth().background(TileColor, TileShape).padding(3.dp),
                        horizontalArrangement = Arrangement.spacedBy(2.dp)
                    ) {
                        items(sections, key = { it.key }) { candidate ->
                            val active = candidate.key == section.key
                            val changed = candidate.items.any { item ->
                                item is FilmStripItem.Numeric && quick.params[item.key]?.isDefault == false
                            }
                            CaptureButton(
                                tag = CaptureTestTags.panelItem("look_section_${candidate.key}"),
                                description = if (changed) "${candidate.label}, changed" else candidate.label,
                                active = active,
                                role = Role.Tab,
                                modifier = Modifier.height(32.dp)
                                    .background(if (active) SelectionColor else Color.Transparent, RoundedCornerShape(7.dp)),
                                onClick = { sectionKey = candidate.key }
                            ) {
                                Row(Modifier.padding(horizontal = 14.dp), verticalAlignment = Alignment.CenterVertically) {
                                    CaptureText(candidate.label, if (active) LabelColor else LookTabText, emphasized = active)
                                    if (changed) Box(Modifier.padding(start = 6.dp).size(5.dp).background(CaptureColors.Accent, CircleShape))
                                }
                            }
                        }
                    }
                    if (section.subsections.size > 1) {
                        LazyRow(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = Alignment.CenterVertically) {
                            items(section.subsections, key = { it.key }) { candidate ->
                                val active = candidate.key == subsection?.key
                                CaptureButton(
                                    tag = CaptureTestTags.panelItem("look_subsection_${candidate.key}"),
                                    description = candidate.label,
                                    active = active,
                                    role = Role.Tab,
                                    modifier = Modifier.height(28.dp),
                                    onClick = { subsectionKey = candidate.key }
                                ) {
                                    Column(horizontalAlignment = Alignment.CenterHorizontally) {
                                        CaptureText(
                                            candidate.label, if (active) LabelColor else LookTabText,
                                            size = 11, emphasized = active, modifier = Modifier.padding(horizontal = 8.dp)
                                        )
                                        Box(
                                            Modifier.padding(top = 3.dp).size(width = 16.dp, height = 2.dp)
                                                .background(if (active) CaptureColors.Accent else Color.Transparent, RoundedCornerShape(1.dp))
                                        )
                                    }
                                }
                            }
                        }
                    }
                    Column(Modifier.fillMaxWidth().verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                        subsection?.items.orEmpty().chunked(3).forEach { row ->
                            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                                row.forEach { item ->
                                    val cell = Modifier.weight(1f)
                                    when (item) {
                                        is FilmStripItem.Numeric -> quick.params[item.key]?.let { LookScrubCell(it, source, cell) }
                                            ?: Spacer(cell)
                                        is FilmStripItem.Discrete -> quick.discretes[item.key]?.let { LookChoiceCell(it, source, cell) }
                                            ?: Spacer(cell)
                                        is FilmStripItem.Flag -> quick.flags[item.key]?.let { LookToggleCell(it, source, cell) }
                                            ?: Spacer(cell)
                                    }
                                }
                                repeat(3 - row.size) { Spacer(Modifier.weight(1f)) }
                            }
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun LookChip(id: String, label: String, active: Boolean, enabled: Boolean, changed: Boolean = false, onClick: () -> Unit) {
    CaptureButton(
        tag = CaptureTestTags.panelItem(id),
        description = if (changed) "$label, changed" else label,
        active = active,
        role = Role.Tab,
        enabled = enabled,
        modifier = Modifier.height(36.dp).background(if (active) SelectionColor else TileColor, TileShape),
        onClick = onClick
    ) {
        Row(Modifier.padding(horizontal = 14.dp), verticalAlignment = Alignment.CenterVertically) {
            CaptureText(label, if (active) LabelColor else LookTabText, emphasized = active)
            if (changed) Box(Modifier.padding(start = 6.dp).size(5.dp).background(CaptureColors.Accent, CircleShape))
        }
    }
}

private val CellHeight = 52.dp
private val LookTabText = Color(0xFFB9BCBE)

@Composable
internal fun Modifier.lookCell(modified: Boolean, enabled: Boolean, container: Color = TileColor): Modifier =
    height(CellHeight).clip(TileShape).background(container)
        .then(if (modified) Modifier.border(1.dp, CaptureColors.Accent.copy(alpha = .55f), TileShape) else Modifier)
        .alpha(if (enabled) 1f else .4f)

@Composable
private fun LookScrubCell(param: FilmSimQuickParam, source: LookSource, modifier: Modifier) {
    ScrubCell(
        tag = CaptureTestTags.panelItem("look_param_${param.key}"),
        label = param.shortLabel, displayValue = param.displayValue, value = param.value,
        defaultValue = param.defaultValue, minimum = param.minimum, maximum = param.maximum, step = param.step,
        enabled = source.enabled,
        onScrub = { source.scrub(param.key, it) }, onReset = { source.reset(param.key) },
        onFinished = { source.finished(param.key) }, modifier = modifier
    )
}

/**
 * A compact scrub cell: label above, value below, a thin bar at the bottom showing where the value sits. Drag
 * anywhere on it to change the value (relative, nothing to aim at); double-tap puts it back to the default.
 */
@Composable
internal fun ScrubCell(
    tag: String,
    label: String,
    displayValue: String,
    value: Float,
    defaultValue: Float,
    minimum: Float,
    maximum: Float,
    step: Float,
    enabled: Boolean,
    onScrub: (Float) -> Unit,
    onReset: () -> Unit,
    onFinished: () -> Unit,
    modifier: Modifier,
    container: Color = TileColor
) {
    val haptics = LocalCaptureHaptics.current
    val steps = (((maximum - minimum) / step).roundToInt() - 1).coerceAtLeast(0)
    val gate = remember(tag, defaultValue) { SliderHapticGate(minimum..maximum, steps, defaultValue, value) }
    // Gesture handlers outlive recompositions, so they read the latest values through these.
    val latestValue by rememberUpdatedState(value)
    val latestScrub by rememberUpdatedState(onScrub)
    val latestReset by rememberUpdatedState(onReset)
    val latestFinished by rememberUpdatedState(onFinished)
    val modified = abs(value - defaultValue) > step / 2f
    val stepPx = with(LocalDensity.current) { maxOf(3.dp.toPx(), 240.dp.toPx() / (steps + 1)) }
    val range = maximum - minimum
    Box(
        modifier.lookCell(modified, enabled, container).testTag(tag)
            .pointerInput(tag, enabled) {
                if (!enabled) return@pointerInput
                detectTapGestures(onDoubleTap = { gate.sync(defaultValue); latestReset() })
            }
            .pointerInput(tag, enabled, stepPx) {
                if (!enabled) return@pointerInput
                var base = 0f
                var travelled = 0f
                detectHorizontalDragGestures(
                    onDragStart = { base = latestValue; travelled = 0f },
                    onHorizontalDrag = { change, delta ->
                        change.consume()
                        travelled += delta
                        val taken = (travelled / stepPx).toInt()
                        val next = (base + taken * step).coerceIn(minimum, maximum)
                        if (next != latestValue) {
                            when (gate.onChange(next)) {
                                SliderHaptic.Detent -> haptics.detent()
                                SliderHaptic.Tick -> haptics.sliderTick()
                                SliderHaptic.None -> Unit
                            }
                            latestScrub(next)
                        }
                    },
                    onDragEnd = { latestFinished() },
                    onDragCancel = { latestFinished() }
                )
            }
            .semantics {
                contentDescription = "$label $displayValue. Drag to adjust, double tap to reset."
                if (!enabled) disabled()
                progressBarRangeInfo = ProgressBarRangeInfo(value.coerceIn(minimum, maximum), minimum..maximum, steps)
                setProgress { target -> onScrub(target.coerceIn(minimum, maximum)); true }
            }
    ) {
        Column(Modifier.align(Alignment.CenterStart).padding(start = 10.dp, end = 10.dp, bottom = 5.dp)) {
            CaptureText(label, MutedLabelColor, size = 10, maxLines = 1)
            CaptureText(displayValue, if (modified) CaptureColors.Accent else LabelColor, size = 15, emphasized = true)
        }
        val accent = CaptureColors.Accent
        Canvas(Modifier.align(Alignment.BottomCenter).fillMaxWidth().height(6.dp).padding(horizontal = 10.dp)) {
            val y = size.height - 2.dp.toPx()
            val position = ((value - minimum) / range).coerceIn(0f, 1f) * size.width
            val origin = ((defaultValue - minimum) / range).coerceIn(0f, 1f) * size.width
            // Starts at the default when it sits inside the range (± controls), else at the minimum.
            val from = if (minimum < defaultValue && defaultValue < maximum) origin else 0f
            drawLine(Color.White.copy(alpha = .14f), Offset(0f, y), Offset(size.width, y), 1.5.dp.toPx())
            drawLine(accent, Offset(minOf(from, position), y), Offset(maxOf(from, position), y), 1.5.dp.toPx())
            drawLine(Color.White.copy(alpha = .5f), Offset(origin, y - 2.dp.toPx()), Offset(origin, y + 2.dp.toPx()), 1.dp.toPx())
        }
    }
}

/** Tap flips it: the label and a small switch on one line, so it fits the same cell as the scrubs. */
@Composable
private fun LookToggleCell(flag: FilmSimQuickFlag, source: LookSource, modifier: Modifier) {
    val haptics = LocalCaptureHaptics.current
    Box(
        modifier.lookCell(false, source.enabled).testTag(CaptureTestTags.panelItem("look_flag_${flag.key}"))
            .captureClickable(shape = TileShape, enabled = source.enabled, role = Role.Switch) {
                haptics.selection()
                source.setFlag(flag.key, !flag.enabled)
            }
            .semantics { contentDescription = "${flag.shortLabel}, ${if (flag.enabled) "on" else "off"}"; stateDescription = if (flag.enabled) "On" else "Off" }
    ) {
        Row(Modifier.align(Alignment.CenterStart).padding(horizontal = 10.dp), verticalAlignment = Alignment.CenterVertically) {
            Column(Modifier.weight(1f)) {
                CaptureText(flag.shortLabel, MutedLabelColor, size = 10, maxLines = 1)
                CaptureText(if (flag.enabled) "On" else "Off", if (flag.enabled) CaptureColors.Accent else LabelColor, size = 15, emphasized = true)
            }
            Box(Modifier.size(width = 30.dp, height = 18.dp).background(if (flag.enabled) CaptureColors.Accent else SelectionColor, RoundedCornerShape(9.dp))) {
                Box(
                    Modifier.align(if (flag.enabled) Alignment.CenterEnd else Alignment.CenterStart).padding(2.dp)
                        .size(14.dp).background(if (flag.enabled) Color.Black else MutedLabelColor, CircleShape)
                )
            }
        }
    }
}

/** Tap moves to the next option, long-press to the previous one; the current option is the value. */
@Composable
private fun LookChoiceCell(discrete: FilmSimQuickDiscrete, source: LookSource, modifier: Modifier) {
    val haptics = LocalCaptureHaptics.current
    val count = discrete.options.size.coerceAtLeast(1)
    fun move(by: Int) = source.scrubDiscrete(discrete.key, (discrete.selectedIndex + by + count) % count)
    Box(
        modifier.lookCell(false, source.enabled).testTag(CaptureTestTags.panelItem("look_choice_${discrete.key}"))
            .captureCombinedClickable(
                shape = TileShape, enabled = source.enabled, role = Role.Button,
                onClick = { haptics.selection(); move(1) },
                onLongClick = { haptics.longPress(); move(-1) },
                onLongClickLabel = "Previous ${discrete.shortLabel}"
            )
            .semantics { contentDescription = "${discrete.shortLabel}, ${discrete.displayValue}. Tap for next, long press for previous." }
    ) {
        Column(Modifier.align(Alignment.CenterStart).padding(horizontal = 10.dp)) {
            CaptureText(discrete.shortLabel, MutedLabelColor, size = 10, maxLines = 1)
            CaptureText(discrete.displayValue, LabelColor, size = 14, emphasized = true, maxLines = 1)
        }
    }
}

/** The plain tone-mapping profile as the same sections/params model Film and AgX use. */
private fun toneQuick(state: CaptureUiState, label: String): FilmSimQuickState {
    val sections = listOf(
        "light" to ("Light" to listOf("renderExposure", "highlights", "shadows", "midtones")),
        "colour" to ("Colour" to listOf("contrast", "saturation", "vibrance")),
        "output" to ("Output" to listOf("whites", "blacks"))
    )
    val params = TonemapCatalog.all.associate { d ->
        val value = if (d.param == null) state.renderExposureTenths / 10f else TonemapCatalog.valueOf(state, d.param).toFloat()
        val modified = if (d.param == null) state.renderExposureTenths != 0 else value.roundToInt() != d.defaultValue.roundToInt()
        d.jsonKey to FilmSimQuickParam(
            key = d.jsonKey, shortLabel = d.longLabel, value = value, defaultValue = d.defaultValue,
            minimum = d.minimum, maximum = d.maximum, step = d.step, decimals = d.decimals,
            displayValue = if (d.param == null) renderExposureLabel(state.renderExposureTenths)
            else (if (value >= 0) "+" else "") + value.roundToInt(),
            isDefault = !modified
        )
    }
    return FilmSimQuickState(
        activePresetName = label, selectedPresetId = null, modified = params.values.any { !it.isDefault },
        sections = sections.map { (key, named) ->
            FilmSimQuickSection(key, named.first, listOf(FilmSimQuickSubsection(key, named.first, named.second.map { FilmStripItem.Numeric(it) })))
        },
        params = params
    )
}

/** Looks grouped by what they are, for the chooser: built-in neutral and AgX looks, then the imported ones. */
private fun lookGroup(label: String): String = when {
    label.startsWith("AgX", ignoreCase = true) -> "AgX"
    label.startsWith("RAWR", ignoreCase = true) || label.equals("sRGB", ignoreCase = true) -> "Neutral"
    else -> "Custom"
}

/** AgX look edits: the RANGE exposure cell is render exposure, every other key an AgX control. */
internal fun dispatchAgx(dispatch: CaptureDispatch, key: String, value: Float?) {
    if (key == AGX_STRIP_EXPOSURE_KEY) {
        dispatch(SetRenderExposureTenths(value?.let { renderExposureTenthsOf(it) } ?: 0))
        return
    }
    val spec = AgxCatalog.byJsonKey(key) ?: return
    dispatch(SetAgxControl(spec.parameter, value?.let(spec::clamp)))
}
