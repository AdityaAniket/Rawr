package com.rawr.camera.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.gestures.detectVerticalDragGestures
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.onSizeChanged
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.rawr.camera.i18n.tr

/*
 * Rawr 17U fork (Paulo, Dec 28): the panels of the dock's screens - the options of a swipe down, the lens filter and LOOK.
 * One rectangle from side to side at the picture's foot, right over the values row, its keys those of that row (the name
 * small over the value); no tabs and no box inside another. A swipe down on it closes it.
 */

/** The height of a row of keys: the values row's own. */
internal val PanelKeyHeight = 36.dp

/** A row of values, each with a line for its place on its scale. */
internal val PanelValueHeight = 42.dp

/** The handle and the first row of keys: where a swipe closes a panel with values to drag. */
internal val PanelHandleRow = 48.dp

@Composable
internal fun PanelSurface(
    tag: String, onClose: () -> Unit, modifier: Modifier = Modifier,
    /** How far down from its top a swipe that closes it can begin: over keys that are dragged it closed by accident (Paulo, Dec 28). */
    closeFrom: androidx.compose.ui.unit.Dp = androidx.compose.ui.unit.Dp.Infinity,
    content: @Composable ColumnScope.() -> Unit
) {
    val haptics = LocalCaptureHaptics.current
    val close by rememberUpdatedState(onClose)
    Column(
        modifier.fillMaxWidth()
            .background(Color(0xFF0E0E10).copy(alpha = sheetAlpha(.92f, LocalKeysAlpha.current)))
            .pointerInput(Unit) { detectTapGestures(onTap = {}) }  // taps between the keys never focus
            .pointerInput(closeFrom) {
                var down = 0f
                var closes = true
                detectVerticalDragGestures(onDragStart = { down = 0f; closes = it.y <= closeFrom.toPx() }, onVerticalDrag = { change, dy ->
                    change.consume()
                    val before = down
                    down += dy
                    if (closes && before <= 32.dp.toPx() && down > 32.dp.toPx()) { haptics.selection(); close() }
                })
            }
            .testTag(tag)
            .padding(bottom = 2.dp),
        horizontalAlignment = Alignment.CenterHorizontally
    ) {
        Box(Modifier.padding(vertical = 5.dp).width(28.dp).height(2.5.dp).background(Color.White.copy(alpha = .4f), CircleShape))
        content()
    }
}

/**
 * A panel to pick from closes by itself after 8 s without a touch, as an option's tray (Paulo, Dec 28): [touches] starts it
 * again, and so does the zoom dial; an explanation on screen or a finger still down holds it.
 */
@Composable
internal fun ClosesByItself(touches: PanelTouches, onClose: () -> Unit) {
    val close by rememberUpdatedState(onClose)
    val help = LocalControlHelp.current
    val held = touches.down || help?.text != null || ZoomDialState.open
    androidx.compose.runtime.LaunchedEffect(touches.count, held) {
        if (held) return@LaunchedEffect
        kotlinx.coroutines.delay(PANEL_IDLE_MS)
        close()
    }
}

internal const val PANEL_IDLE_MS = 8_000L

internal class PanelTouches {
    var count by androidx.compose.runtime.mutableIntStateOf(0)
    var down by androidx.compose.runtime.mutableStateOf(false)
}

/** Counts every touch on the panel, whoever takes it. */
internal fun Modifier.countsTouches(touches: PanelTouches): Modifier = pointerInput(touches) {
    awaitPointerEventScope {
        try {
            while (true) {
                val pressed = awaitPointerEvent(androidx.compose.ui.input.pointer.PointerEventPass.Initial).changes.any { it.pressed }
                if (pressed != touches.down) { touches.down = pressed; touches.count++ }
            }
        } finally { touches.down = false }
    }
}

/** A key of a panel. [value] empty: the name alone, in the middle. */
internal class PanelItem(
    val label: String,
    val value: String,
    val active: Boolean,
    val tag: String,
    val help: String,
    val description: String,
    val enabled: Boolean = true,
    /** Its values to pick from: a tap opens them in its row. */
    val choices: (() -> List<ChoiceItem>)? = null,
    val onDoubleTap: (() -> Unit)? = null,
    /** In place of the explanation. */
    val onHold: (() -> Unit)? = null,
    /** Dimmed, still answering a tap (it says why). */
    val dim: Boolean = false,
    /** A dot in its corner: what is in use is in there. */
    val dot: Boolean = false,
    /** Drawn in place of the name. */
    val symbol: (androidx.compose.ui.graphics.drawscope.DrawScope.(Color) -> Unit)? = null,
    val onTap: () -> Unit = {}
)

/** [count] keys in rows of up to [across], as even as they go: 10 are 4, 3 and 3. */
internal fun panelRows(count: Int, across: Int): List<Int> {
    if (count <= 0) return emptyList()
    val rows = (count + across - 1) / across
    return List(rows) { count / rows + if (it < count % rows) 1 else 0 }
}

@Composable
internal fun PanelKey(item: PanelItem, modifier: Modifier = Modifier, wide: Boolean = false, onTap: () -> Unit = item.onTap) {
    val haptics = LocalCaptureHaptics.current
    val showHelp = rememberControlHelp()
    Box(
        modifier.fillMaxHeight().alpha(if (item.enabled && !item.dim) 1f else .4f).testTag(item.tag).dockCell(item.active)
            .captureCombinedClickable(
                shape = CaptureTextRippleShape, enabled = item.enabled, role = Role.Button,
                onLongClickLabel = "Explain", onLongClick = item.onHold ?: { showHelp(item.help) },
                onDoubleClick = item.onDoubleTap?.let { reset -> { haptics.selection(); reset() } }
            ) { haptics.selection(); onTap() }
            .semantics { contentDescription = tr(item.description) },
        contentAlignment = Alignment.Center
    ) {
        if (item.symbol != null) {
            val color = if (item.active) DockLayout.AccentText else overPicture(Color(0xFFC9CCD1))
            androidx.compose.foundation.Canvas(Modifier.size(18.dp)) { item.symbol.invoke(this, color) }
        } else PanelFace(item.label, item.value, item.active, if (wide) Modifier.padding(horizontal = 6.dp) else Modifier)
        if (item.dot) Box(Modifier.align(Alignment.TopEnd).padding(top = 6.dp, end = 7.dp).size(4.dp)
            .background(DockLayout.AccentText, CircleShape).testTag("${item.tag}_dot"))
    }
}

/** How many places of a row with [free] ones left a key takes, for its [value] to be read whole. */
internal fun valueSpan(value: String, free: Int): Int =
    if (value.length <= 9) 1 else kotlin.math.ceil((value.length * 7.6f + 14f) / 76f).toInt().coerceIn(1, 1 + free.coerceAtLeast(0))

/** The name small over the value, as the values row writes them. */
@Composable
internal fun PanelFace(label: String, value: String, active: Boolean, modifier: Modifier = Modifier) {
    val color = if (active) DockLayout.AccentText else overPicture(Color(0xFFC9CCD1))
    Column(modifier.padding(horizontal = if (value.isEmpty()) 3.dp else 5.dp), horizontalAlignment = Alignment.CenterHorizontally) {
        if (value.isEmpty()) Text(tr(label), color = color, fontFamily = CaptureMono, fontWeight = FontWeight.SemiBold,
            fontSize = if (label.length > 9) 10.sp else 11.sp, lineHeight = 14.sp, maxLines = 1, softWrap = false, modifier = Modifier.marqueeIfLong())
        else {
            Text(tr(label), color = overPicture(DockLayout.Label), fontFamily = CaptureMono, fontWeight = FontWeight.SemiBold,
                fontSize = 7.5.sp, lineHeight = 9.sp, letterSpacing = .5.sp, maxLines = 1, softWrap = false,
                modifier = Modifier.marqueeIfLong())
            Text(tr(value), color = color, fontFamily = CaptureMono, fontWeight = FontWeight.SemiBold,
                fontSize = 12.sp, lineHeight = 15.sp, maxLines = 1, softWrap = false, modifier = Modifier.marqueeIfLong())
        }
    }
}

/** An arrow going back round: as it came. */
internal val ResetSymbol: androidx.compose.ui.graphics.drawscope.DrawScope.(Color) -> Unit = { color ->
    val r = size.minDimension * .34f
    val c = androidx.compose.ui.geometry.Offset(size.width / 2f, size.height * .54f)
    drawArc(color, -70f, 300f, false, androidx.compose.ui.geometry.Offset(c.x - r, c.y - r), androidx.compose.ui.geometry.Size(2 * r, 2 * r),
        style = androidx.compose.ui.graphics.drawscope.Stroke(1.4.dp.toPx(), cap = androidx.compose.ui.graphics.StrokeCap.Round))
    val h = size.minDimension * .17f
    val tip = androidx.compose.ui.geometry.Offset(c.x - h * .9f, c.y - r)
    drawPath(androidx.compose.ui.graphics.Path().apply {
        moveTo(tip.x, tip.y)
        lineTo(tip.x + 1.6f * h, tip.y - h)
        lineTo(tip.x + 1.6f * h, tip.y + h)
        close()
    }, color)
}

/** The width a key wants for its name alone, in dp: the name's letters (10 sp when long) and its sides. */
internal fun nameWidth(name: String): Float = maxOf(52f, name.length * (if (name.length > 9) 6.3f else 7.2f) + 14f)

/** [byName]: each key as wide as its name asks, the row still whole. */
@Composable
internal fun PanelRow(items: List<PanelItem>, byName: Boolean = false, onTap: (PanelItem) -> Unit = { it.onTap() }) {
    Row(Modifier.fillMaxWidth().height(PanelKeyHeight)) {
        items.forEach { PanelKey(it, Modifier.weight(if (byName) nameWidth(tr(it.label)) else 1f)) { onTap(it) } }
    }
}

/** A panel with values: a tap on one gives the panel's place to its ruler, a drag shows it large over the panel. */
@Composable
internal fun ValuePanel(
    tag: String, hand: TuneHand, values: List<TuneItem>, onClose: () -> Unit, modifier: Modifier = Modifier,
    content: @Composable ColumnScope.() -> Unit
) {
    hand.GivesBack()
    val open = values.firstOrNull { it.id == hand.openId }
    val dragged = values.firstOrNull { it.id == hand.dragId }
    Box(modifier, contentAlignment = Alignment.TopCenter) {
        if (open != null) Box(Modifier.padding(start = 6.dp, end = 6.dp, bottom = 4.dp)) {
            StripSheet("value_ruler", { hand.openId = null }) { hand.OpenRuler(open) }
        } else PanelSurface(tag, onClose, closeFrom = PanelHandleRow, content = content)
        hand.Value(dragged ?: open, dragged != null)
    }
}

/**
 * One row of [TuneItem]s and [PanelItem]s; [across]: a last row with fewer keeps the width of the others, but for a long choice,
 * which takes the free places it needs (the paper read "Supra Endur").
 */
@Composable
internal fun ValueRow(items: List<Any>, hand: TuneHand, across: Int = items.size) {
    var free = across - items.size
    val spans = items.map { item -> if (item is PanelItem) valueSpan(item.value, free).also { free -= it - 1 } else 1 }
    Row(Modifier.fillMaxWidth().height(PanelValueHeight).onSizeChanged { hand.travelPx = it.width * .6f }) {
        items.forEachIndexed { i, item ->
            if (item is TuneItem) androidx.compose.runtime.key(item.id) {
                TuneTouchKey(item, hand, Modifier.weight(1f), dock = true) { hand.open(item) }
            } else if (item is PanelItem) androidx.compose.runtime.key(item.tag) { PanelKey(item, Modifier.weight(spans[i].toFloat())) }
        }
        if (free > 0) androidx.compose.foundation.layout.Spacer(Modifier.weight(free.toFloat()))
    }
}

/** Keys as wide as their names, moving sideways; the row starts by the one in use. */
@Composable
internal fun PanelScrollRow(items: List<PanelItem>, first: PanelItem? = null) {
    val state = androidx.compose.runtime.remember {
        androidx.compose.foundation.lazy.LazyListState((items.indexOfFirst { it.active } - 1).coerceAtLeast(0))
    }
    Row(Modifier.fillMaxWidth().height(PanelKeyHeight)) {
        if (first != null) PanelKey(first, Modifier.width(74.dp))
        androidx.compose.foundation.lazy.LazyRow(Modifier.weight(1f).fillMaxHeight(), state = state) {
            items(items.size, key = { items[it].tag }) { PanelKey(items[it], Modifier.widthIn(min = 74.dp), wide = true) }
        }
    }
}
