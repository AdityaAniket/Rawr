package com.rawr.camera.ui

import com.rawr.camera.i18n.tr

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.gestures.detectHorizontalDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableFloatStateOf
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
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.onSizeChanged
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.onClick
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.rawr.camera.architecture.CaptureQuickEvent
import com.rawr.camera.model.HIGHLIGHT_THRESHOLD_DEFAULT
import com.rawr.camera.model.HighlightQuickMode
import com.rawr.camera.model.ViewfinderQuickState
import com.rawr.camera.settings.model.CaptureSharpeningLevel
import com.rawr.camera.settings.model.LookSettings
import java.util.Locale
import kotlin.math.abs
import kotlin.math.roundToInt

/** A value of the strip that is dragged: its scale and what setting it does. */
internal class TuneScale(
    val value: Float,
    val default: Float,
    val min: Float,
    val max: Float,
    val step: Float,
    val text: (Float) -> String,
    val set: (Float) -> Unit
) {
    val changed: Boolean get() = abs(value - default) > step * .5f
    fun fraction(v: Float): Float = ((v - min) / (max - min)).coerceIn(0f, 1f)
    val count: Int get() = ((max - min) / step).roundToInt() + 1
    fun at(index: Int): Float = (min + index * step).coerceIn(min, max)
    fun indexOf(v: Float): Int = ((v - min) / step).roundToInt().coerceIn(0, count - 1)
    /** [raw] on the nearest step, inside the scale. */
    fun snap(raw: Float): Float = (((raw - min) / step).roundToInt() * step + min).coerceIn(min, max)
}

internal class TuneItem(
    val id: String,
    val label: String,
    val shown: String,
    val help: String,
    val enabled: Boolean,
    val scale: TuneScale?,
    /** Finger travel per step on the ruler. */
    val spacing: Dp = 8.dp,
    /** The value list a tap opens; null: a tap on a scale opens the ruler. */
    val choices: (() -> List<ChoiceItem>)? = null,
    val tap: (() -> Unit)? = null,
    /** Shown faded, still set by a drag: what it belongs to is switched off. */
    val dim: Boolean = false
)

/** Every key of the strip, in its first order (EDIT hides and moves them, as the other rows'). */
internal val TuneIds = listOf("tune_hl", "tune_comp", "tune_range", "tune_shadows", "tune_sharp", "tune_nr")

/**
 * Rawr 17U fork (Paulo, Dec 26): the values used most, one swipe up on the picture away, with no key added to the
 * screen. One row over the picture's foot in the VIEW sheet's place; every key is a slider: a sideways drag on it
 * changes its value at once, shown large above it. A tap opens the list (HIGHLIGHTS, SHARPENING), switches (NOISE
 * REDUCTION) or opens the ruler ISO has; a double tap goes back to the first value, a long press explains. RANGE and
 * SHADOWS are added to the look in use and never change it (SettingsValues.withLookTrim).
 */
@Composable
internal fun TuneStrip(
    quick: ViewfinderQuickState,
    onEvent: (CaptureQuickEvent) -> Unit,
    onClose: () -> Unit,
    modifier: Modifier = Modifier
) {
    val nightOn by com.rawr.camera.night.NightSettings.modeOn.collectAsState()
    val mode = DockLayout.modeKey(quick.isVideo, nightOn)
    val editing = DockLayout.editing
    val items = DockLayout.ordered(mode, "tune", tuneItems(quick, onEvent)) { it.id }
        .filter { editing || !DockLayout.isHidden(mode, it.id) }
    val ids = items.map { it.id }

    val hand = remember { TuneHand() }
    val list = remember { SheetList() }
    fun usable(id: String?) = items.firstOrNull { it.id == id }?.takeIf { it.enabled && it.scale != null && !editing }
    val open = usable(hand.openId)
    val dragged = usable(hand.dragId)
    hand.GivesBack()
    LaunchedEffect(editing) { list.open = null; hand.openId = null }

    Box(modifier.occupies("tune"), contentAlignment = Alignment.TopCenter) {
        StripSheet("tune_strip", onClose) {
            val choices = list.open
            if (choices != null) SheetListRow(choices, CaptureDimens.ControlGap, StripContentHeight) { list.open = null }
            else if (open != null) hand.OpenRuler(open)
            else Row(
                Modifier.fillMaxSize().onSizeChanged { hand.travelPx = it.width * .6f },
                horizontalArrangement = Arrangement.spacedBy(CaptureDimens.ControlGap)
            ) {
                items.forEach { item ->
                    key(item.id) {
                        DockEditable(mode, "tune", item.id, ids, Modifier.weight(1f)) {
                            TuneTouchKey(item, hand, Modifier.fillMaxWidth()) {
                                if (item.choices != null) list.open = SheetList.Open(item.label, item.help, item.choices)
                                else if (item.tap != null) item.tap.invoke()
                                else hand.open(item)
                            }
                        }
                    }
                }
            }
        }
        hand.Value(dragged ?: open?.takeIf { list.open == null }, dragged != null)
    }
}

/** The value in the hand on a strip or a panel of [TuneItem]s: its ruler open by a tap, or dragged on its key. */
internal class TuneHand {
    var openId by mutableStateOf<String?>(null)
    var dragId by mutableStateOf<String?>(null)
    private var rulerDrag by mutableStateOf(false)
    var live by mutableFloatStateOf(0f)
    private var touched by mutableIntStateOf(0)
    /** The finger's travel that runs a whole scale on a key. */
    var travelPx = 1f

    fun open(item: TuneItem) { item.scale?.let { live = it.value; openId = item.id; touched++ } }

    /** Left open, the ruler gives the keys back a few seconds after the last touch, as ISO's. */
    @Composable
    fun GivesBack() = LaunchedEffect(openId, rulerDrag, touched) {
        if (openId != null && !rulerDrag) {
            kotlinx.coroutines.delay(4_000)
            openId = null
        }
    }

    @Composable
    fun OpenRuler(item: TuneItem) {
        val showHelp = rememberControlHelp()
        val scale = item.scale ?: return
        Ruler("\u21BA " + scale.text(scale.default), { touched++; live = scale.default; scale.set(scale.default) }) { place ->
            TuneRuler(item, place, { live = it }, { rulerDrag = it }, { showHelp(item.help) }, { openId = null })
        }
    }

    /** The value in hand, large above the strip. */
    @Composable
    fun Value(item: TuneItem?, onKey: Boolean) {
        item?.scale?.let { s -> RulerValue(item.label, s.text(if (onKey || rulerDrag) live else s.value)) }
    }
}

/**
 * A key of a [TuneItem]: a tap does [onTap], a sideways drag changes its value in place, a double tap goes back to the first
 * value, a long press explains.
 */
@Composable
internal fun TuneTouchKey(item: TuneItem, hand: TuneHand, modifier: Modifier, dock: Boolean = false, onTap: () -> Unit) {
    val haptics = LocalCaptureHaptics.current
    val showHelp = rememberControlHelp()
    val now by rememberUpdatedState(item)
    val tapped by rememberUpdatedState(onTap)
    val hasScale = item.scale != null
    fun tap() {
        if (!now.enabled) return
        haptics.selection()
        tapped()
    }
    TuneKey(
        item, if (hand.dragId == item.id) hand.live else null,
        modifier.testTag(item.id)
            .pointerInput(item.id, hasScale) {
                detectTapGestures(
                    onLongPress = { showHelp(now.help) },
                    onDoubleTap = if (!hasScale) null else ({
                        now.takeIf { it.enabled }?.scale?.let { haptics.selection(); it.set(it.default) }
                    }),
                    onTap = { tap() }
                )
            }
            // Right is more, as on the ISO and EV keys; six tenths of the strip run the whole scale.
            .pointerInput(item.id) {
                var raw = 0f
                detectHorizontalDragGestures(
                    onDragStart = {
                        now.takeIf { it.enabled }?.scale?.let { s ->
                            raw = s.value
                            hand.live = s.value
                            hand.dragId = now.id
                            haptics.selection()
                        }
                    },
                    onDragEnd = { hand.dragId = null },
                    onDragCancel = { hand.dragId = null },
                    onHorizontalDrag = { change, amount ->
                        change.consume()
                        val s = now.scale
                        if (hand.dragId != null && s != null) {
                            raw = (raw + amount * (s.max - s.min) / hand.travelPx.coerceAtLeast(1f)).coerceIn(s.min, s.max)
                            val next = s.snap(raw)
                            if (abs(next - hand.live) > s.step * .5f) {
                                hand.live = next
                                s.set(next)
                                haptics.sliderTick()
                            }
                        }
                    }
                )
            }
            .semantics {
                contentDescription = "${item.label} ${item.shown}"
                onClick { tap(); true }
            },
        dock
    )
}

/** The open ruler of a value: ISO's (StripSheet.kt); the scale follows the finger, a long press explains, a tap closes. */
@Composable
internal fun TuneRuler(item: TuneItem, modifier: Modifier, onLive: (Float) -> Unit, onDrag: (Boolean) -> Unit, onHelp: () -> Unit, onTap: () -> Unit) {
    val haptics = LocalCaptureHaptics.current
    val now by rememberUpdatedState(item.scale)
    val scale = item.scale ?: return
    val labels = remember(item.id) { List(scale.count) { scale.text(scale.at(it)) } }
    var index by remember(item.id) { mutableIntStateOf(scale.indexOf(scale.value)) }
    var dragPx by remember(item.id) { mutableFloatStateOf(0f) }
    var dragging by remember(item.id) { mutableStateOf(false) }
    LaunchedEffect(scale.value, dragging) { if (!dragging) index = scale.indexOf(scale.value) }
    val spacing = with(androidx.compose.ui.platform.LocalDensity.current) { item.spacing.toPx() }
    RulerScale(labels, index, dragPx, spacing, 1, null, scale.indexOf(scale.default), modifier.testTag("tune_ruler")
        .pointerInput(item.id) { detectTapGestures(onLongPress = { haptics.longPress(); onHelp() }, onTap = { onTap() }) }
        .pointerInput(item.id) {
            fun end() { dragging = false; dragPx = 0f; onDrag(false) }
            detectHorizontalDragGestures(
                onDragStart = { dragging = true; dragPx = 0f; now?.let { onLive(it.value) }; onDrag(true) },
                onDragEnd = { end() }, onDragCancel = { end() },
                onHorizontalDrag = { change, amount ->
                    change.consume()
                    now?.let { s ->
                        dragPx += amount
                        val before = index
                        while (abs(dragPx) >= spacing) {
                            val step = if (dragPx < 0) 1 else -1
                            if (index + step !in 0 until s.count) { dragPx = 0f; break }
                            index += step
                            dragPx += step * spacing
                        }
                        if (index != before) {
                            onLive(s.at(index))
                            s.set(s.at(index))
                            haptics.sliderTick()
                        }
                    }
                }
            )
        })
}

/** A key: its name, its value and, for a value with a scale, where it is on it (from the middle where it goes both ways). */
@Composable
private fun TuneKey(item: TuneItem, live: Float?, modifier: Modifier, dock: Boolean) {
    val changed = item.scale?.changed == true || live != null
    val color = if (changed) DockLayout.AccentText else overPicture(Color(0xFFC9CCD1))
    // [dock]: on a panel, a key of the values row with a line for its place on the scale.
    Box((if (dock) modifier.fillMaxHeight() else modifier.height(StripContentHeight)).alpha(if (item.enabled && !item.dim) 1f else .4f)
        .then(if (dock) Modifier.dockCell(false) else Modifier.viewfinderChip()), contentAlignment = Alignment.TopCenter) {
        Column(Modifier.padding(start = 4.dp, end = 4.dp, top = 6.dp), horizontalAlignment = Alignment.CenterHorizontally) {
            Text(tr(item.label), color = overPicture(DockLayout.Label), fontFamily = CaptureMono, fontWeight = FontWeight.SemiBold,
                fontSize = 7.5.sp, lineHeight = 9.sp, letterSpacing = .5.sp, maxLines = 1, softWrap = false,
                modifier = Modifier.marqueeIfLong())
            Text(item.shown, color = color, fontFamily = CaptureMono, fontWeight = FontWeight.SemiBold,
                fontSize = if (item.shown.length > 6) 10.sp else 11.5.sp, lineHeight = 15.sp, maxLines = 1, softWrap = false,
                modifier = Modifier.marqueeIfLong())
        }
        val scale = item.scale
        if (scale != null) Canvas(Modifier.align(Alignment.BottomCenter).fillMaxWidth().padding(start = 7.dp, end = 7.dp, bottom = 6.dp).height(2.dp)) {
            val r = CornerRadius(size.height / 2f, size.height / 2f)
            drawRoundRect(Color.White.copy(alpha = .16f), cornerRadius = r)
            val from = if (scale.min < 0f) scale.fraction(0f) else 0f
            val to = scale.fraction(live ?: scale.value)
            val w = maxOf(abs(to - from) * size.width, size.height)
            if (dock && scale.min < 0f) drawRect(Color.White.copy(alpha = .5f), Offset(from * size.width - .5.dp.toPx(), -2.dp.toPx()),
                Size(1.dp.toPx(), 6.dp.toPx()))
            drawRoundRect(color, Offset((minOf(from, to) * size.width).coerceAtMost(size.width - w), 0f), Size(w, size.height), r)
        }
    }
}

/** In full: the strip and its lists have the room, or roll a long name. */
private fun HighlightQuickMode.fullLabel(): String = when (this) {
    HighlightQuickMode.Off -> "OFF"
    HighlightQuickMode.Propagation -> "PROPAGATION"
    HighlightQuickMode.Opposed -> "OPPOSED"
}

private fun signed(v: Float): String = v.roundToInt().let { if (it > 0) "+$it" else "$it" }

private fun tuneItems(quick: ViewfinderQuickState, onEvent: (CaptureQuickEvent) -> Unit): List<TuneItem> {
    val free = !quick.locked
    val highlight = quick.highlight
    val opposed = highlight.mode == HighlightQuickMode.Opposed
    val tone = quick.lookTune
    val range = tone?.range
    return buildList {
        add(TuneItem("tune_hl", "HIGHLIGHTS", highlight.mode.fullLabel(), HELP_TUNE_HL, free,
            if (!opposed) null else TuneScale(highlight.threshold, HIGHLIGHT_THRESHOLD_DEFAULT, .5f, 2f, .05f,
                { "%.2f".format(Locale.US, it) }) { onEvent(CaptureQuickEvent.SetHighlightThreshold(it)) },
            choices = {
                HighlightQuickMode.entries.map { m ->
                    ChoiceItem(m.fullLabel(), "", m == highlight.mode, "tune_hl_${m.name}") { onEvent(CaptureQuickEvent.SetHighlightMode(m)) }
                }
            }))
        add(TuneItem("tune_comp", "COMPRESSION", if (opposed) highlight.compression.roundToInt().toString() else "\u2014", HELP_TUNE_COMP, free && opposed,
            if (!opposed) null else TuneScale(highlight.compression, highlight.compressionDefault, 0f, 300f, 5f,
                { it.roundToInt().toString() }) { onEvent(CaptureQuickEvent.SetHighlightCompression(it)) }))
        add(TuneItem("tune_range", "RANGE", range?.let { "%.1f".format(Locale.US, it) } ?: "\u2014", HELP_TUNE_RANGE, free && range != null,
            if (tone == null || range == null) null else TuneScale(range, tone.lookRange, LookSettings.DR_TARGET_MIN, LookSettings.DR_TARGET_MAX, .1f,
                { "%.1f".format(Locale.US, it) }) { onEvent(CaptureQuickEvent.SetLookRange(it)) }, spacing = 6.dp))
        add(TuneItem("tune_shadows", "SHADOWS", tone?.let { signed(it.shadows) } ?: "\u2014", HELP_TUNE_SHADOWS, free && tone != null,
            if (tone == null) null else TuneScale(tone.shadows, tone.lookShadows, -100f, 100f, 1f, ::signed) {
                onEvent(CaptureQuickEvent.SetLookShadows(it))
            }, spacing = 4.dp))
        if (!quick.isVideo) add(TuneItem("tune_sharp", "SHARPENING", if (quick.sharpeningEnabled) quick.sharpeningLevel.label.uppercase() else "OFF",
            HELP_SHARP, free, null, choices = { sharpeningChoices(quick, onEvent) }))
        add(TuneItem("tune_nr", "NOISE REDUCTION", if (quick.denoiseEnabled) "ON" else "OFF", HELP_NR, free, null,
            tap = { onEvent(CaptureQuickEvent.ToggleDenoise) }))
    }
}

/** SHARP's values to pick from (the strip and the VIEW sheet). */
internal fun sharpeningChoices(quick: ViewfinderQuickState, onEvent: (CaptureQuickEvent) -> Unit): List<ChoiceItem> =
    listOf(ChoiceItem("OFF", "", !quick.sharpeningEnabled, "sharpening_off") {
        onEvent(CaptureQuickEvent.SetSharpening(false, quick.sharpeningLevel))
    }) + CaptureSharpeningLevel.entries.map { l ->
        ChoiceItem(l.label.uppercase(), "", quick.sharpeningEnabled && l == quick.sharpeningLevel, "sharpening_${l.name}") {
            onEvent(CaptureQuickEvent.SetSharpening(true, l))
        }
    }

private const val HELP_TUNE_HL =
    "Highlights: how blown-out areas are rebuilt. OFF; PROPAGATION spreads colour from around them; OPPOSED works them out from the other colours. Tap to choose. With OPPOSED, drag sideways to set how bright an area must be to count as blown out (1.00 is the sensor's limit); a double tap puts it back."
private const val HELP_TUNE_COMP =
    "Compression: how softly rebuilt highlights roll off to white. Higher keeps more detail in them, but flatter. Drag sideways, or tap for the ruler; a double tap puts it back. Works with OPPOSED."
private const val HELP_TUNE_RANGE =
    "Range: how many stops of light are kept before bright and dark areas are brought closer together. Lower shows more in skies and shade, but flatter. It is added to the look in use and does not change it. Drag sideways; a double tap goes back to the look's own."
private const val HELP_TUNE_SHADOWS =
    "Shadows: lighter (+) or darker (-) dark areas. It is added to the look in use and does not change it. Drag sideways; a double tap goes back to the look's own."
