package com.rawr.camera.settings.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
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
import com.rawr.camera.settings.model.LookControl
import com.rawr.camera.settings.model.LookSettings
import com.rawr.camera.ui.CaptureColors
import com.rawr.camera.ui.CaptureText
import com.rawr.camera.ui.MutedLabelColor
import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.ceil
import kotlin.math.cos
import kotlin.math.exp
import kotlin.math.hypot
import kotlin.math.roundToInt
import kotlin.math.sqrt

internal val EQUALIZER_NODE_NAMES = listOf("Red", "Orange", "Yellow", "Green", "Cyan", "Blue", "Lavender", "Magenta")
private val EQUALIZER_SHORT_NAMES = listOf("Red", "Orng", "Yel", "Grn", "Cyan", "Blue", "Lav", "Mag")

/**
 * The curve the colour equalizer draws through its eight nodes: a periodic radial-basis interpolation over the hue
 * circle (the same kernel and solve as the render, so the line on screen is the line that is applied).
 */
internal object EqualizerCurve {
    /** The node angles in degrees, wrapped to [-180, 180): 45 degrees apart from 20 degrees, moved by [placement]. */
    fun nodeAngles(placement: Double): DoubleArray = DoubleArray(8) { k -> wrap(k * 45.0 + placement + 20.0) }

    fun wrap(deg: Double): Double = ((deg + 180.0) % 360.0 + 360.0) % 360.0 - 180.0

    private fun kernel(c: Double, d: Double): Double {
        val m = ceil(3.0 * sqrt(c)).toInt()
        var s = 0.0
        for (l in 0 until m) s += exp(-(l * l).toDouble() / c) * cos(l * d)
        return s
    }

    /** The weights that make the interpolation pass through [y] at [nodes] (radians); [y] itself if the solve fails. */
    private fun weights(nodes: DoubleArray, y: DoubleArray, c: Double): DoubleArray {
        val n = nodes.size
        val a = Array(n) { i -> DoubleArray(n + 1) { j -> if (j < n) kernel(c, abs(nodes[i] - nodes[j])) else y[i] } }
        for (col in 0 until n) {
            var best = col
            for (r in col + 1 until n) if (abs(a[r][col]) > abs(a[best][col])) best = r
            if (abs(a[best][col]) < 1e-12) return y
            val t = a[col]; a[col] = a[best]; a[best] = t
            for (r in col + 1 until n) {
                val f = a[r][col] / a[col][col]
                for (k in col..n) a[r][k] -= f * a[col][k]
            }
        }
        val w = DoubleArray(n)
        for (i in n - 1 downTo 0) {
            var s = a[i][n]
            for (j in i + 1 until n) s -= a[i][j] * w[j]
            w[i] = s / a[i][i]
        }
        return w
    }

    /**
     * The curve at each whole degree from -180 to 179, in the sliders' own units: [kind] 0 is hue (degrees; [smoothing]
     * is the hue curve control), 1 and 2 are saturation and brightness (percent, the render's gain never below 0).
     */
    fun sample(kind: Int, values: DoubleArray, placement: Double, smoothing: Double): DoubleArray {
        val nodes = DoubleArray(8) { Math.toRadians(nodeAngles(placement)[it]) }
        val y = DoubleArray(8) { if (kind == 0) Math.toRadians(values[it]) else 1.0 + values[it] / 100.0 }
        val c = if (kind == 0) PI / smoothing else PI
        val w = weights(nodes, y, c)
        return DoubleArray(360) { i ->
            val h = Math.toRadians(i - 180.0)
            var v = 0.0
            for (k in 0 until 8) v += w[k] * kernel(c, abs(h - nodes[k]))
            if (kind == 0) Math.toDegrees(v) else (maxOf(v, 0.0) - 1.0) * 100.0
        }
    }
}

/**
 * The colour equalizer's eight nodes of one kind (hue, saturation or brightness) as a curve over the hue circle: a strip
 * of the colours along the bottom, the curve above it with a dot at each node. Drag a dot up or down (it is only picked up
 * when you touch it); double-tap it to clear it. The dots sit at the node's place on darktable's hue circle (moved by the
 * node placement) and the line is the interpolation the render uses between them.
 */
@Composable
internal fun ColorEqualizerCurve(look: LookSettings, set: (LookSettings) -> Unit, which: Int, onSliders: () -> Unit) {
    val first = listOf(LookControl.EqHueRed, LookControl.EqSatRed, LookControl.EqBrightRed)[which].ordinal
    val controls = List(8) { LookControl.entries[first + it] }
    val range = controls[0].max
    val unit = if (which == 0) "°" else " %"
    val placement = look[LookControl.EqNodePlacement].toDouble()
    val smoothing = look[LookControl.EqHueSmoothing].toDouble()
    val angles = remember(placement) { EqualizerCurve.nodeAngles(placement) }
    val strip = remember { List(360) { RextoneColourScale.colourAtUcsHue(it - 180.0) } }
    val swatches = remember(placement) { List(8) { RextoneColourScale.colourAtUcsHue(angles[it]) } }
    var picked by rememberSaveable { mutableIntStateOf(0) }
    val latest by rememberUpdatedState(look)
    val change by rememberUpdatedState(set)
    val accent = CaptureColors.Accent
    val measurer = rememberTextMeasurer()
    Column(Modifier.fillMaxWidth().padding(top = 4.dp)) {
        Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.SpaceBetween) {
            CaptureText("${EQUALIZER_NODE_NAMES[picked]}  %+.1f%s".format(look[controls[picked]], unit), color = Color.White, size = 12,
                modifier = Modifier.testTag(lookEditorTag("eq_value")))
            CaptureText("Sliders", color = accent, size = 11,
                modifier = Modifier.clickable(onClick = onSliders).padding(vertical = 6.dp).testTag(lookEditorTag("eq_sliders")))
        }
        Canvas(
            Modifier.fillMaxWidth().height(164.dp).testTag(lookEditorTag("eq_bars"))
                .pointerInput(which, placement) {
                    val inset = 12.dp.toPx(); val labels = 22.dp.toPx(); val strip = 12.dp.toPx()
                    fun x(a: Double) = inset + ((a + 180.0) / 360.0 * (size.width - 2 * inset)).toFloat()
                    val plot = size.height - labels - strip - 4.dp.toPx()
                    fun y(v: Float) = plot / 2f - (v / range).coerceIn(-1f, 1f) * plot / 2f
                    fun nodeAt(p: Offset): Int {
                        var best = -1; var dist = 30.dp.toPx()
                        for (k in 0 until 8) {
                            val d = hypot(x(angles[k]) - p.x, y(latest[controls[k]]) - p.y)
                            if (d < dist) { dist = d; best = k }
                        }
                        return best
                    }
                    var dragging = -1; var grab = 0f
                    detectDragGestures(
                        onDragStart = { p ->
                            dragging = nodeAt(p)
                            if (dragging >= 0) { picked = dragging; grab = y(latest[controls[dragging]]) - p.y }
                        },
                        onDragEnd = { dragging = -1 }, onDragCancel = { dragging = -1 }
                    ) { c, _ ->
                        if (dragging >= 0) {
                            c.consume()
                            val v = ((1f - 2f * (c.position.y + grab) / plot) * range).coerceIn(-range, range)
                            change(latest.with(controls[dragging], (v * 2f).roundToInt() / 2f))
                        }
                    }
                }
                .pointerInput(which, placement) {
                    val inset = 12.dp.toPx(); val labels = 22.dp.toPx(); val strip = 12.dp.toPx()
                    fun x(a: Double) = inset + ((a + 180.0) / 360.0 * (size.width - 2 * inset)).toFloat()
                    val plot = size.height - labels - strip - 4.dp.toPx()
                    fun y(v: Float) = plot / 2f - (v / range).coerceIn(-1f, 1f) * plot / 2f
                    fun nodeAt(p: Offset): Int {
                        var best = -1; var dist = 30.dp.toPx()
                        for (k in 0 until 8) {
                            val d = hypot(x(angles[k]) - p.x, y(latest[controls[k]]) - p.y)
                            if (d < dist) { dist = d; best = k }
                        }
                        return best
                    }
                    detectTapGestures(
                        onTap = { p -> nodeAt(p).let { if (it >= 0) picked = it } },
                        onDoubleTap = { p ->
                            val k = nodeAt(p)
                            if (k >= 0) { picked = k; change(latest.with(controls[k], controls[k].default)) }
                        }
                    )
                }
        ) {
            val inset = 12.dp.toPx(); val labelH = 22.dp.toPx(); val stripH = 12.dp.toPx()
            val w = size.width - 2 * inset
            val plot = size.height - labelH - stripH - 4.dp.toPx()
            fun x(a: Double) = inset + ((a + 180.0) / 360.0 * w).toFloat()
            fun y(v: Float) = plot / 2f - (v / range).coerceIn(-1f, 1f) * plot / 2f
            // The hue strip: the colour at each place along the circle.
            for (i in 0 until 360) drawRect(strip[i], Offset(inset + i / 360f * w, plot + 4.dp.toPx()), Size(w / 360f + 1f, stripH))
            drawLine(Color.White.copy(alpha = .25f), Offset(inset, plot / 2), Offset(inset + w, plot / 2), 1.dp.toPx(),
                pathEffect = PathEffect.dashPathEffect(floatArrayOf(10f, 10f)))
            val values = DoubleArray(8) { latest[controls[it]].toDouble() }
            val samples = EqualizerCurve.sample(which, values, placement, look[LookControl.EqHueSmoothing].toDouble())
            val line = Path()
            samples.forEachIndexed { i, v ->
                val px = inset + i / 360f * w; val py = y(v.toFloat())
                if (i == 0) line.moveTo(px, py) else line.lineTo(px, py)
            }
            drawPath(line, Color.Black.copy(alpha = .45f), style = Stroke(4.dp.toPx()))
            drawPath(line, Color.White, style = Stroke(2.dp.toPx()))
            val label = TextStyle(color = MutedLabelColor, fontSize = 9.sp, fontFamily = FontFamily.Monospace)
            for (k in 0 until 8) {
                val cx = x(angles[k]); val cy = y(latest[controls[k]])
                drawCircle(Color.Black.copy(alpha = .6f), 8.dp.toPx(), Offset(cx, cy))
                drawCircle(swatches[k], 6.dp.toPx(), Offset(cx, cy))
                if (k == picked) drawCircle(accent, 9.dp.toPx(), Offset(cx, cy), style = Stroke(1.5.dp.toPx()))
                val r = measurer.measure(EQUALIZER_SHORT_NAMES[k], label)
                drawText(r, topLeft = Offset((cx - r.size.width / 2f).coerceIn(0f, size.width - r.size.width), plot + 4.dp.toPx() + stripH + 3.dp.toPx()),
                    color = if (k == picked) accent else MutedLabelColor)
            }
        }
    }
}
