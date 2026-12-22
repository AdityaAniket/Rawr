package com.rawr.camera.settings.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.PathEffect
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.drawText
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.rememberTextMeasurer
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.rawr.camera.settings.model.CurvePoint
import com.rawr.camera.settings.model.CurveSpline
import com.rawr.camera.settings.model.GradingCurves
import com.rawr.camera.settings.model.LookSettings
import com.rawr.camera.ui.CaptureColors
import com.rawr.camera.ui.CaptureText
import com.rawr.camera.ui.MutedLabelColor
import com.rawr.camera.ui.TileColor
import kotlin.math.hypot
import kotlinx.coroutines.launch

/** The axes of a curve editor: both run [lo] to [hi]; points stay [minDx] apart and there are at most [maxPoints]. */
internal data class CurveAxes(
    val lo: Float, val hi: Float, val minDx: Float, val maxPoints: Int, val gridStep: Float, val majorEvery: Int,
    val labels: List<Pair<Float, String>>, val markAt: Float?,
    /** Brightness as drawn: a curve's values are stored in light, and shown through this encoding (identity when null). */
    val view: ViewScale? = null
) {
    companion object {
        /** Grading curves: scene light in stops from mid-grey. */
        val Stops = CurveAxes(GradingCurves.SPAN_MIN, GradingCurves.SPAN_MAX, GradingCurves.MIN_DX, GradingCurves.MAX_POINTS, 1f, 2,
            listOf(-8f to "-8", -4f to "-4", 0f to "0", 4f to "+4", 8f to "+8"), 0f)
        /**
         * Custom curve: the curve is stored in linear light, 0 to 1, but both axes are drawn in the screen's brightness
         * (sRGB encoding), so a straight line is "no change" to the eye, the shadows get room, and mid-grey is marked.
         */
        val Linear = CurveAxes(0f, 1f, 0.002f, LookSettings.BASE_CURVE_MAX, 0.125f, 2,
            listOf(0f to "0", SrgbView.encode(0.18f) to "grey", 1f to "1"), SrgbView.encode(0.18f), SrgbView)
    }
}

/** A monotone mapping between stored values and the axis they are drawn on. */
internal interface ViewScale {
    fun encode(v: Float): Float
    fun decode(v: Float): Float
}

/** The sRGB transfer function (the brightness the screen shows for a linear value). */
internal object SrgbView : ViewScale {
    override fun encode(v: Float): Float = if (v <= 0.0031308f) 12.92f * v else 1.055f * Math.pow(v.toDouble(), 1 / 2.4).toFloat() - 0.055f
    override fun decode(v: Float): Float = if (v <= 0.04045f) v / 12.92f else Math.pow(((v + 0.055f) / 1.055f).toDouble(), 2.4).toFloat()
}

private val CHANNEL_COLOURS = listOf(Color(0xFFF4F4F4), Color(0xFFE5534B), Color(0xFF4CB86B), Color(0xFF4C8DFF))
private val CHANNEL_NAMES = listOf("Luminance", "Red", "Green", "Blue")

/**
 * The grading curve editor. The axes are scene light in stops from mid-grey, in and out, [GradingCurves.SPAN_MIN] to
 * [GradingCurves.SPAN_MAX] (the curves act before the tonemap). Tap to add a point, drag a point to move it, double-tap
 * it to remove it. Points keep their order and stay [GradingCurves.MIN_DX] stops apart, as the render requires.
 */
@Composable
internal fun RextoneCurveEditor(
    curves: GradingCurves, channel: Int, onChange: (List<CurvePoint>) -> Unit, modifier: Modifier = Modifier,
    histogram: IntArray? = null, axes: CurveAxes = CurveAxes.Stops, title: String? = null,
    onGestureStart: () -> Unit = {}
) {
    val points by rememberUpdatedState(curves.channel(channel))
    val change by rememberUpdatedState(onChange)
    val gestureStart by rememberUpdatedState(onGestureStart)
    var dragging by remember(channel) { mutableIntStateOf(-1) }
    val measurer = rememberTextMeasurer()
    val accent = CaptureColors.Accent
    val lo = axes.lo; val hi = axes.hi
    val enc: (Float) -> Float = axes.view?.let { v -> v::encode } ?: { it }
    val dec: (Float) -> Float = axes.view?.let { v -> v::decode } ?: { it }
    BoxWithConstraints(modifier, contentAlignment = Alignment.Center) {
        // The graph is square: one stop is as long across as it is up.
        val side = minOf(maxWidth, maxHeight) - 28.dp
        Canvas(
            Modifier.size(side).testTag(rextoneCurveTag("canvas"))
                .pointerInput(channel, axes) {
                    fun toX(px: Float) = dec(lo + (px / size.width) * (hi - lo))
                    fun toY(py: Float) = dec(lo + (1f - py / size.height) * (hi - lo))
                    fun px(p: CurvePoint) = Offset((enc(p.x) - lo) / (hi - lo) * size.width, (1f - (enc(p.y) - lo) / (hi - lo)) * size.height)
                    fun nearest(at: Offset): Int {
                        val reach = 28.dp.toPx()
                        var best = -1; var dist = reach
                        points.forEachIndexed { i, p -> val d = hypot(px(p).x - at.x, px(p).y - at.y); if (d < dist) { dist = d; best = i } }
                        return best
                    }
                    fun move(i: Int, at: Offset) {
                        val list = points.toMutableList()
                        val minX = if (i > 0) list[i - 1].x + axes.minDx else dec(lo)
                        val maxX = if (i < list.lastIndex) list[i + 1].x - axes.minDx else dec(hi)
                        // The end nodes stay at the ends of the graph and only move up and down.
                        val atEnd = i == 0 || i == list.lastIndex
                        list[i] = CurvePoint(if (atEnd) list[i].x else toX(at.x).coerceIn(minX, maxX), toY(at.y).coerceIn(dec(lo), dec(hi)))
                        change(list)
                    }
                    fun insert(at: Offset): Int {
                        val list = points.toMutableList()
                        if (list.size >= axes.maxPoints) return -1
                        val x = toX(at.x).coerceIn(dec(lo), dec(hi))
                        if (list.any { kotlin.math.abs(it.x - x) < axes.minDx }) return -1
                        val index = list.indexOfFirst { it.x > x }.let { if (it < 0) list.size else it }
                        list.add(index, CurvePoint(x, CurveSpline(points).eval(x).coerceIn(dec(lo), dec(hi))))
                        change(list)
                        return index
                    }
                    kotlinx.coroutines.coroutineScope {
                        launch {
                            detectTapGestures(
                                onTap = { at -> if (nearest(at) < 0) { gestureStart(); insert(at) } },
                                onDoubleTap = { at ->
                                    val i = nearest(at)
                                    if (i in 1 until points.lastIndex) { gestureStart(); change(points.toMutableList().also { it.removeAt(i) }) }
                                }
                            )
                        }
                        launch {
                            detectDragGestures(
                                onDragStart = { at -> gestureStart(); dragging = nearest(at).takeIf { it >= 0 } ?: insert(at) },
                                onDragEnd = { dragging = -1 }, onDragCancel = { dragging = -1 }
                            ) { change, _ -> change.consume(); if (dragging in points.indices) move(dragging, change.position) }
                        }
                    }
                }
        ) {
            val w = size.width; val h = size.height
            fun x(v: Float) = (v - lo) / (hi - lo) * w
            fun y(v: Float) = (1f - (v - lo) / (hi - lo)) * h
            drawRect(Color(0x330D0F10))
            // Where the picture's light is: quarter-stop bins from -10 to +8, square-rooted so small tails still show.
            if (histogram != null && histogram.size == 72) {
                val peak = histogram.max().coerceAtLeast(1).toFloat()
                val bin = w / 72f
                histogram.forEachIndexed { i, n ->
                    val bar = kotlin.math.sqrt(n / peak) * h * 0.45f
                    drawRect(Color.White.copy(alpha = .16f), Offset(i * bin, h - bar), androidx.compose.ui.geometry.Size(bin, bar))
                }
            }
            val steps = ((hi - lo) / axes.gridStep).toInt()
            for (k in 0..steps) {
                val v = lo + k * axes.gridStep
                val c = if (axes.markAt != null && kotlin.math.abs(v - axes.markAt) < 1e-4f) accent.copy(alpha = .45f)
                    else Color.White.copy(alpha = if (k % axes.majorEvery == 0) .12f else .05f)
                drawLine(c, Offset(x(v), 0f), Offset(x(v), h), 1.dp.toPx())
                drawLine(c, Offset(0f, y(v)), Offset(w, y(v)), 1.dp.toPx())
            }
            // The same light after this channel's curve. Each bin is a block of equal density between its two edges;
            // the curve maps the edges, and the bin's count is shared among the output bins that span covers.
            if (histogram != null && histogram.size == 72 && !points.all { it.x == it.y }) {
                val peak = histogram.max().coerceAtLeast(1).toFloat()
                val spline = CurveSpline(points)
                val out = FloatArray(72)
                histogram.forEachIndexed { i, n ->
                    if (n == 0) return@forEachIndexed
                    val a = ((spline.eval(lo + i / 4f) - lo) * 4f).coerceIn(0f, 72f)
                    val b = ((spline.eval(lo + (i + 1) / 4f) - lo) * 4f).coerceIn(0f, 72f)
                    val from = minOf(a, b); val to = maxOf(a, b)
                    if (to - from < 1e-4f) {
                        out[from.toInt().coerceAtMost(71)] += n.toFloat()
                    } else {
                        for (j in from.toInt()..minOf(to.toInt(), 71)) {
                            val overlap = minOf(to, j + 1f) - maxOf(from, j.toFloat())
                            if (overlap > 0f) out[j] += n * overlap / (to - from)
                        }
                    }
                }
                val path = Path()
                out.forEachIndexed { i, n ->
                    val px = (i + 0.5f) * w / 72f; val py = h - kotlin.math.sqrt(n / peak).coerceAtMost(1f) * h * 0.45f
                    if (i == 0) path.moveTo(px, py) else path.lineTo(px, py)
                }
                drawPath(path, accent.copy(alpha = .7f), style = Stroke(1.5.dp.toPx()))
            }
            val label = TextStyle(color = MutedLabelColor, fontSize = 9.sp, fontFamily = FontFamily.Monospace)
            for ((t, text) in axes.labels) {
                val r = measurer.measure(text, label)
                drawText(r, topLeft = Offset((x(t) - r.size.width / 2f).coerceIn(2f, w - r.size.width - 2f), h - r.size.height - 2.dp.toPx()))
            }
            drawLine(Color.White.copy(alpha = .3f), Offset(x(lo), y(lo)), Offset(x(hi), y(hi)), 1.dp.toPx(),
                pathEffect = PathEffect.dashPathEffect(floatArrayOf(10f, 10f)))
            fun path(list: List<CurvePoint>): Path {
                val spline = CurveSpline(list)
                val p = Path()
                val step = (hi - lo) / 400f
                var v = lo
                p.moveTo(x(v), y(enc(spline.eval(dec(v)).coerceIn(dec(lo), dec(hi)))))
                while (v < hi) { v = (v + step).coerceAtMost(hi); p.lineTo(x(v), y(enc(spline.eval(dec(v)).coerceIn(dec(lo), dec(hi))))) }
                return p
            }
            for (c in 0..3) if (c != channel && !curves.channel(c).all { it.x == it.y })
                drawPath(path(curves.channel(c)), CHANNEL_COLOURS[c].copy(alpha = .3f), style = Stroke(1.5.dp.toPx()))
            val colour = CHANNEL_COLOURS[channel]
            val line = path(points)
            drawPath(line, Color.Black.copy(alpha = .45f), style = Stroke(4.dp.toPx()))
            drawPath(line, colour, style = Stroke(2.dp.toPx()))
            points.forEachIndexed { i, p ->
                val at = Offset(x(enc(p.x)), y(enc(p.y)))
                drawCircle(Color.Black.copy(alpha = .6f), 8.dp.toPx(), at)
                drawCircle(if (i == dragging) accent else colour, if (i == dragging) 7.dp.toPx() else 5.dp.toPx(), at)
            }
        }
        Box(Modifier.align(Alignment.Center).offset(y = side / 2 + 14.dp).testTag(rextoneCurveTag("hint"))) {
            CaptureText("Tap: add  ·  Drag: move  ·  Double-tap: remove", color = com.rawr.camera.ui.LabelColor.copy(alpha = .8f), size = 10)
        }
        Box(Modifier.size(side)) {
            CaptureText(title ?: CHANNEL_NAMES[channel], color = com.rawr.camera.ui.LabelColor, size = 11,
                modifier = Modifier.align(Alignment.TopStart).padding(start = 8.dp, top = 6.dp))
        }
    }
}

/** Replaces the controls panel while the curve editor is open: channel dots, Reset and Done. */
@Composable
internal fun RextoneCurveBar(curves: GradingCurves, channel: Int, onChannel: (Int) -> Unit, onReset: () -> Unit, onDone: () -> Unit, modifier: Modifier = Modifier, showChannels: Boolean = true,
    canUndo: Boolean = false, onUndo: () -> Unit = {}, onStraight: (() -> Unit)? = null) {
    Row(modifier.fillMaxWidth().background(Color(0xFF0D0F10)).padding(horizontal = 14.dp, vertical = 10.dp),
        verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
        Spacer(Modifier.weight(1f))
        if (showChannels) for (c in 0..3) {
            val edited = !curves.channel(c).all { it.x == it.y }
            Box(
                Modifier.size(28.dp).clip(CircleShape).border(if (c == channel) 2.dp else 1.dp, CHANNEL_COLOURS[c], CircleShape)
                    .clickable { onChannel(c) }.testTag(rextoneCurveTag("channel_$c")),
                contentAlignment = Alignment.Center
            ) { if (edited) Box(Modifier.size(10.dp).background(CHANNEL_COLOURS[c], CircleShape)) }
        }
        Box(Modifier.height(34.dp).clip(RoundedCornerShape(9.dp)).background(TileColor).clickable(enabled = canUndo, onClick = onUndo)
            .padding(horizontal = 10.dp).testTag(rextoneCurveTag("undo")), contentAlignment = Alignment.Center) {
            CaptureText("Undo", color = if (canUndo) com.rawr.camera.ui.LabelColor else com.rawr.camera.ui.LabelColor.copy(alpha = .35f))
        }
        if (onStraight != null) Box(Modifier.height(34.dp).clip(RoundedCornerShape(9.dp)).background(TileColor).clickable(onClick = onStraight)
            .padding(horizontal = 10.dp).testTag(rextoneCurveTag("straight")), contentAlignment = Alignment.Center) {
            CaptureText("Straight line", color = com.rawr.camera.ui.LabelColor)
        }
        Box(Modifier.height(34.dp).clip(RoundedCornerShape(9.dp)).background(TileColor).clickable(onClick = onReset)
            .padding(horizontal = 10.dp).testTag(rextoneCurveTag("reset")), contentAlignment = Alignment.Center) {
            CaptureText("Reset", color = com.rawr.camera.ui.LabelColor)
        }
        Box(Modifier.height(34.dp).clip(RoundedCornerShape(9.dp)).background(CaptureColors.Accent).clickable(onClick = onDone)
            .padding(horizontal = 12.dp).testTag(rextoneCurveTag("done")), contentAlignment = Alignment.Center) {
            CaptureText("Done", color = Color.Black)
        }
    }
}

private fun rextoneCurveTag(slug: String) = SettingsTestTags.row("Rextone", "curve_$slug")
