package com.rawr.camera.settings.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.ui.draw.clip
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.unit.dp
import com.rawr.camera.settings.model.LookSettings
import com.rawr.camera.settings.model.LookTonemap
import com.rawr.camera.ui.CaptureColors
import com.rawr.camera.ui.CaptureText
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.withContext
import kotlin.math.pow

/** A colour to run through the tonemap: scene-linear Rec.2020 with luminance 1, so a stop count sets its brightness. */
private class TestColour(val name: String, r: Float, g: Float, b: Float, val swatch: Color) {
    val rgb: FloatArray = run {
        val y = 0.2627f * r + 0.6780f * g + 0.0593f * b
        floatArrayOf(r / y, g / y, b / y)
    }
}

private val TEST_COLOURS = listOf(
    TestColour("Grey", 1f, 1f, 1f, Color.White),
    TestColour("Red", 1f, .12f, .08f, Color(0xFFE5483B)),
    TestColour("Orange", 1f, .35f, .05f, Color(0xFFF08A24)),
    TestColour("Yellow", 1f, .9f, .08f, Color(0xFFEBD52E)),
    TestColour("Green", .1f, 1f, .15f, Color(0xFF3DBE5A)),
    TestColour("Blue", .08f, .15f, 1f, Color(0xFF3B6FE0)),
    TestColour("Magenta", 1f, .1f, .9f, Color(0xFFD044C8))
)

private const val STOP_MIN = -10f
private const val STOP_MAX = 8f
private const val STEPS = 72  // quarter stops, as the histogram's bins
private const val SWATCH_STOPS = 1f
private const val MID_GREY = 0.18f

/** Linear Rec.2020 to linear sRGB primaries. */
private fun toSrgbLinear(c: FloatArray): FloatArray = floatArrayOf(
    1.6605f * c[0] - 0.5876f * c[1] - 0.0728f * c[2],
    -0.1246f * c[0] + 1.1329f * c[1] - 0.0083f * c[2],
    -0.0182f * c[0] - 0.1006f * c[1] + 1.1187f * c[2]
)

private fun srgbEncode(v: Float): Float {
    val x = v.coerceIn(0f, 1f)
    return if (x <= 0.0031308f) 12.92f * x else 1.055f * x.pow(1f / 2.4f) - 0.055f
}

private class GraphData(val ramp: FloatArray, val after: List<Color>, val before: List<Color>, val outHistogram: FloatArray?, val inHistogram: FloatArray?)

private const val OUT_BINS = 128

private fun scene(c: TestColour, stops: Float): FloatArray {
    val k = MID_GREY * 2f.pow(stops)
    return floatArrayOf(c.rgb[0] * k, c.rgb[1] * k, c.rgb[2] * k)
}

/** The tonemaps with a CPU curve to draw. */
internal fun LookSettings.hasTonemapGraph() =
    tonemap == LookTonemap.Sigmoid || tonemap == LookTonemap.Filmic || tonemap == LookTonemap.CustomCurve ||
        tonemap == LookTonemap.ProfileCurve || tonemap == LookTonemap.AgX

/**
 * The tonemap as a curve: scene light in stops from middle grey across, display brightness up, with the picture's
 * histogram behind. A coloured test input draws its red, green and blue results as three lines, so channels that part
 * show a hue shift. Under it, each test colour before and after the tonemap at one stop above middle grey.
 */
@Composable
internal fun RextoneTonemapGraph(look: LookSettings, histogram: IntArray?, exposureEv: Float = 0f, profileCurve: FloatArray? = null,
                        agxControls: FloatArray? = null) {
    if (!look.hasTonemapGraph()) return
    var picked by rememberSaveable { mutableIntStateOf(0) }
    // The run is a few dozen colours through a compiled tonemap (microseconds), so it is done as the sliders move
    // instead of after a pause.
    val data = remember(look, picked, exposureEv, histogram, profileCurve, agxControls?.toList()) {
        // The tonemap sees the scene light after Render EV, so the curve sits that many stops to the left of the
        // histogram when the exposure is raised.
        val colour = TEST_COLOURS[picked]
        val rampN = STEPS + 1
        val input = FloatArray((2 * rampN + TEST_COLOURS.size) * 3)
        var n = 0
        for (i in 0..STEPS) scene(colour, STOP_MIN + (STOP_MAX - STOP_MIN) * i / STEPS + exposureEv).forEach { input[n++] = it }
        TEST_COLOURS.forEach { c -> scene(c, SWATCH_STOPS + exposureEv).forEach { input[n++] = it } }
        for (i in 0..STEPS) scene(TEST_COLOURS[0], STOP_MIN + (STOP_MAX - STOP_MIN) * i / STEPS + exposureEv).forEach { input[n++] = it }
        val out = TonemapCurveNative.sample(look.toControls(), profileCurve, agxControls.takeIf { look.tonemap == LookTonemap.AgX }, input) ?: return@remember null
        val ramp = out.copyOfRange(0, rampN * 3)
        val after = TEST_COLOURS.indices.map { k ->
            val o = (rampN + k) * 3
            Color(out[o].coerceIn(0f, 1f), out[o + 1].coerceIn(0f, 1f), out[o + 2].coerceIn(0f, 1f))
        }
        val before = TEST_COLOURS.map { c ->
            val sl = toSrgbLinear(scene(c, SWATCH_STOPS + exposureEv))
            Color(srgbEncode(sl[0]), srgbEncode(sl[1]), srgbEncode(sl[2]))
        }
        // The picture's light after the tonemap: each scene bin lands where the grey curve puts its centre.
        // The picture's light on a display-brightness axis (dark to bright), with and without the tonemap. Each scene bin
        // is a block of equal density between its two edges; the mapping takes the edges and the count is shared among
        // the output bins that span covers (as the curve editor does).
        val grey = (rampN + TEST_COLOURS.size) * 3
        fun tonemapped(f: Float): Float {
            val lo = f.toInt().coerceIn(0, STEPS - 1)
            val t = f - lo
            return out[grey + lo * 3 + 1] * (1 - t) + out[grey + (lo + 1) * 3 + 1] * t
        }
        fun plain(f: Float): Float = srgbEncode(MID_GREY * 2f.pow(STOP_MIN + f * (STOP_MAX - STOP_MIN) / STEPS + exposureEv))
        fun spread(map: (Float) -> Float): FloatArray? {
            if (histogram == null || histogram.size != STEPS) return null
            val bins = FloatArray(OUT_BINS)
            histogram.forEachIndexed { i, count ->
                if (count == 0) return@forEachIndexed
                val a0 = map(i.toFloat()).coerceIn(0f, 1f) * OUT_BINS
                val a1 = map(i + 1f).coerceIn(0f, 1f) * OUT_BINS
                val from = minOf(a0, a1)
                val to = maxOf(a0, a1)
                if (to - from < 1e-3f) bins[from.toInt().coerceAtMost(OUT_BINS - 1)] += count.toFloat()
                else for (j in from.toInt()..minOf(to.toInt(), OUT_BINS - 1)) {
                    val overlap = minOf(to, j + 1f) - maxOf(from, j.toFloat())
                    if (overlap > 0f) bins[j] += count * overlap / (to - from)
                }
            }
            // A light blur: the source has only quarter-stop bins, so the spread is otherwise spiky.
            val kernel = floatArrayOf(1f, 4f, 6f, 4f, 1f)
            return FloatArray(OUT_BINS) { j ->
                var acc = 0f; var wsum = 0f
                for (k in -2..2) { val q = j + k; if (q in 0 until OUT_BINS) { acc += bins[q] * kernel[k + 2]; wsum += kernel[k + 2] } }
                acc / wsum
            }
        }
        val outHist = spread(::tonemapped)
        val inHist = spread(::plain)
        GraphData(ramp, after, before, outHist, inHist)
    }
    val d = data ?: return
    Column(Modifier.fillMaxWidth().padding(bottom = 8.dp).testTag(lookEditorTag("tonemap_graph"))) {
      Row(Modifier.fillMaxWidth()) {
        val grid = Color.White.copy(alpha = .10f)
        val bars = Color.White.copy(alpha = .14f)
        Canvas(Modifier.size(176.dp)) {
            val w = size.width
            val h = size.height
            fun x(stops: Float) = (stops - STOP_MIN) / (STOP_MAX - STOP_MIN) * w
            fun y(v: Float) = (1f - v.coerceIn(0f, 1f)) * h
            if (histogram != null && histogram.size == 72) {
                val peak = histogram.max().coerceAtLeast(1).toFloat()
                val bin = w / histogram.size
                histogram.forEachIndexed { i, n ->
                    val bh = kotlin.math.sqrt(n / peak) * h * .6f
                    drawRect(bars, Offset(i * bin, h - bh), Size(bin, bh))
                }
            }
            for (s in -8..6 step 2) drawLine(grid, Offset(x(s.toFloat()), 0f), Offset(x(s.toFloat()), h), 1f)
            for (v in listOf(.25f, .5f, .75f)) drawLine(grid, Offset(0f, y(v)), Offset(w, y(v)), 1f)
            drawLine(Color.White.copy(alpha = .30f), Offset(x(0f), 0f), Offset(x(0f), h), 1.5f)
            val stroke = Stroke(width = 2.2f)
            val channels = if (picked == 0) listOf(Color.White to 1) else listOf(Color(0xFFFF5A4D) to 0, Color(0xFF4DDC6E) to 1, Color(0xFF5B8CFF) to 2)
            channels.forEach { (colour, channel) ->
                val path = Path()
                for (i in 0..STEPS) {
                    val px = x(STOP_MIN + (STOP_MAX - STOP_MIN) * i / STEPS)
                    val py = y(d.ramp[i * 3 + channel])
                    if (i == 0) path.moveTo(px, py) else path.lineTo(px, py)
                }
                drawPath(path, colour.copy(alpha = if (picked == 0) .95f else .85f), style = stroke)
            }
        }
        Column(Modifier.weight(1f).padding(start = 12.dp)) {
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                TEST_COLOURS.take(4).forEachIndexed { i, c -> ColourRing(c, picked == i) { picked = i } }
            }
            Row(Modifier.fillMaxWidth().padding(top = 6.dp), horizontalArrangement = Arrangement.SpaceBetween) {
                TEST_COLOURS.drop(4).forEachIndexed { k, c -> ColourRing(c, picked == k + 4) { picked = k + 4 } }
                Box(Modifier.size(28.dp))
            }
            if (d.inHistogram != null && d.outHistogram != null) {
                Column(Modifier.padding(top = 12.dp)) {
                    DisplayHistogram(d.inHistogram, "Before", "output_histogram_before")
                    Box(Modifier.size(6.dp))
                    DisplayHistogram(d.outHistogram, "After", "output_histogram")
                }
            }
        }
      }
        Row(Modifier.fillMaxWidth().padding(top = 8.dp), horizontalArrangement = Arrangement.spacedBy(4.dp)) {
            TEST_COLOURS.forEachIndexed { i, c ->
                Column(Modifier.weight(1f)) {
                    Canvas(Modifier.fillMaxWidth().height(26.dp).testTag(lookEditorTag("hue_swatch_${c.name.lowercase()}"))) {
                        drawRect(d.before[i], Offset.Zero, Size(size.width, size.height / 2))
                        drawRect(d.after[i], Offset(0f, size.height / 2), Size(size.width, size.height / 2))
                    }
                }
            }
        }
        CaptureText("Strips and swatches: top without the tonemap, bottom with it", color = CaptureColors.Muted, size = 9,
            modifier = Modifier.padding(top = 2.dp))
    }
}

/** One histogram on the display-brightness axis, dark to bright, drawn as a smooth filled shape. */
@Composable
private fun DisplayHistogram(bins: FloatArray, label: String, tag: String) {
    Box(Modifier.fillMaxWidth().height(30.dp).testTag(lookEditorTag(tag))) {
        Canvas(Modifier.fillMaxWidth().height(30.dp)) {
            val peak = bins.max().coerceAtLeast(1f)
            val path = Path()
            path.moveTo(0f, size.height)
            var px = 0f
            var py = size.height
            bins.forEachIndexed { i, n ->
                val x = (i + .5f) / bins.size * size.width
                val y = size.height - kotlin.math.sqrt(n / peak) * size.height
                path.quadraticTo(px, py, (px + x) / 2f, (py + y) / 2f)
                px = x; py = y
            }
            path.lineTo(px, py)
            path.lineTo(size.width, size.height)
            path.close()
            drawPath(path, Color.White.copy(alpha = .22f))
            drawLine(Color.White.copy(alpha = .25f), Offset(0f, size.height), Offset(size.width, size.height), 1f)
        }
        CaptureText(label, color = CaptureColors.Muted, size = 9, modifier = Modifier.align(androidx.compose.ui.Alignment.TopStart).padding(start = 2.dp))
    }
}

/** A colour choice for the graph: a ring in that colour, thicker when picked. */
@Composable
private fun ColourRing(c: TestColour, picked: Boolean, onPick: () -> Unit) {
    Box(Modifier.size(28.dp).clip(CircleShape)
        .border(if (picked) 4.dp else 2.dp, c.swatch.copy(alpha = if (picked) 1f else .6f), CircleShape)
        .clickable(onClick = onPick).testTag(lookEditorTag("graph_colour_${c.name.lowercase()}")))
}
