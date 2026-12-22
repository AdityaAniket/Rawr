package com.rawr.camera.settings.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.clickable
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.drawText
import androidx.compose.ui.text.rememberTextMeasurer
import androidx.compose.ui.unit.sp
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.unit.dp
import com.rawr.camera.settings.model.LookSettings
import com.rawr.camera.ui.CaptureColors
import kotlin.math.atan2
import kotlin.math.cos
import kotlin.math.hypot
import kotlin.math.sin

/**
 * The hue colours at full chroma, one stop per degree, for a sweep gradient. A sweep runs clockwise from the right on
 * screen and the hue runs anticlockwise, so the stop at angle a holds the hue 360 - a.
 */
private val ringStops: Array<Pair<Float, Color>> by lazy {
    Array(361) { a -> a / 360f to RextoneColourScale.disc(RextoneColourScale.WHEEL_CHROMA, ((360 - a) % 360).toDouble()) }
}

private val DiscColour = Color(0xFF14171A)

/**
 * Hue (degrees) and chroma (%, 0 to 100) as one dark disc inside a thin ring of the hue colours (the ring shows full
 * chroma, the colours darktable paints behind its hue and chroma sliders). The angle is the hue and the distance from the
 * centre the chroma, out to [RextoneColourScale.WHEEL_CHROMA] (30 % on the slider scale). A tap puts the dot there; a drag
 * moves the dot by as much as the finger moves, so the finger never has to cover it, and a pin above it shows the colour
 * being set. Double-tap puts both back to their defaults. A value past the rim (the sliders go further than the wheel) keeps the dot on the rim with an outer ring.
 */
@Composable
internal fun RextoneWheel(hue: Float, chroma: Float, onChange: (hue: Float, chroma: Float) -> Unit, modifier: Modifier = Modifier, onReset: () -> Unit = {}) {
    val reset by rememberUpdatedState(onReset)
    val change by rememberUpdatedState(onChange)
    val current by rememberUpdatedState(hue to chroma)
    val accent = CaptureColors.Accent
    val maxPercent = (RextoneColourScale.WHEEL_CHROMA * 100).toFloat()
    var active by remember { mutableStateOf(false) }
    val measurer = rememberTextMeasurer()
    Canvas(
        modifier
            .pointerInput(Unit) {
                fun set(p: Offset) {
                    val c = Offset(size.width / 2f, size.height / 2f)
                    val dx = p.x - c.x; val dy = c.y - p.y
                    val r = size.width / 2f
                    val d = hypot(dx, dy) / r
                    val h = if (d < 0.01f) current.first else Math.toDegrees(atan2(dy, dx).toDouble()).let { if (it < 0) it + 360 else it }.toFloat()
                    change(h, d.coerceAtMost(1f) * maxPercent)
                }
                fun puck(): Offset {
                    val r = size.width / 2f
                    val dist = (current.second / maxPercent).coerceIn(0f, 1f) * r
                    val rad = Math.toRadians(current.first.toDouble())
                    return Offset(r + dist * cos(rad).toFloat(), r - dist * sin(rad).toFloat())
                }
                var at = Offset.Zero
                detectDragGestures(
                    onDragStart = { at = puck(); active = true },
                    onDragEnd = { active = false }, onDragCancel = { active = false }
                ) { c, drag -> c.consume(); at += drag; set(at) }
            }
            .pointerInput(Unit) { detectTapGestures(onTap = { p ->
                val c = Offset(size.width / 2f, size.height / 2f)
                val dx = p.x - c.x; val dy = c.y - p.y
                val d = (hypot(dx, dy) / (size.width / 2f)).coerceAtMost(1f)
                val h = Math.toDegrees(atan2(dy, dx).toDouble()).let { if (it < 0) it + 360 else it }.toFloat()
                change(h, d * maxPercent)
            }, onDoubleTap = { reset() }) }
            .testTag(lookEditorTag("wheel"))
    ) {
        val r = size.width / 2f
        val ring = r * (7f / 75f)
        drawCircle(DiscColour, r - ring, center)
        // Rings at a third and two thirds, and a cross through the centre, so distance and direction can be read.
        val faint = Color.White.copy(alpha = .07f)
        drawCircle(faint, (r - ring) / 3f, center, style = Stroke(1.dp.toPx()))
        drawCircle(faint, (r - ring) * 2f / 3f, center, style = Stroke(1.dp.toPx()))
        drawLine(faint, Offset(center.x - r + ring, center.y), Offset(center.x + r - ring, center.y), 1.dp.toPx())
        drawLine(faint, Offset(center.x, center.y - r + ring), Offset(center.x, center.y + r - ring), 1.dp.toPx())
        drawCircle(Brush.sweepGradient(colorStops = ringStops, center = center), r - ring / 2f, center, style = Stroke(ring))
        val rad = Math.toRadians(hue.toDouble())
        val dist = (chroma / maxPercent).coerceIn(0f, 1f) * (r - ring)
        val at = Offset(center.x + dist * cos(rad).toFloat(), center.y - dist * sin(rad).toFloat())
        // The colour the dot sets (given a little chroma so the hue shows even when it is nearly neutral).
        val colour = RextoneColourScale.disc(chroma.coerceAtMost(maxPercent).div(100f).coerceAtLeast(RextoneColourScale.WHEEL_CHROMA.toFloat() * 0.35f).toDouble(), hue.toDouble())
        drawLine(colour.copy(alpha = .8f), center, at, 1.5.dp.toPx())
        drawCircle(Color.White.copy(alpha = .5f), 2.dp.toPx(), center)
        drawCircle(Color.Black.copy(alpha = .6f), 9.dp.toPx(), at)
        drawCircle(colour, 7.dp.toPx(), at)
        drawCircle(Color.White, 7.dp.toPx(), at, style = Stroke(1.5.dp.toPx()))
        if (chroma > maxPercent + 0.05f) drawCircle(Color.White.copy(alpha = .8f), 11.5.dp.toPx(), at, style = Stroke(1.dp.toPx()))
        if (active) {
            // A pin with the colour and its numbers, above the dot (below it near the top) and inside the wheel's box.
            val text = measurer.measure("%.0f°  %.1f %%".format(hue, chroma), TextStyle(color = Color.White, fontSize = 11.sp))
            val sw = 14.dp.toPx(); val pad = 7.dp.toPx(); val gap = 26.dp.toPx()
            val pw = sw + pad * 3 + text.size.width; val ph = maxOf(text.size.height.toFloat(), sw) + pad * 1.4f
            val above = at.y - gap - ph >= 0f
            val top = if (above) at.y - gap - ph else at.y + gap
            val left = (at.x - pw / 2f).coerceIn(0f, size.width - pw)
            drawRoundRect(Color(0xF0101214), Offset(left, top), Size(pw, ph), CornerRadius(8.dp.toPx()))
            drawRoundRect(colour, Offset(left, top), Size(pw, ph), CornerRadius(8.dp.toPx()), style = Stroke(1.5.dp.toPx()))
            drawCircle(colour, sw / 2f, Offset(left + pad + sw / 2f, top + ph / 2f))
            drawText(text, topLeft = Offset(left + pad * 2 + sw, top + (ph - text.size.height) / 2f))
            drawLine(colour, at, Offset(at.x, if (above) top + ph else top), 1.5.dp.toPx())
        }
    }
}

/** The four ways of one range as a wheel with its luminance slider beside it. */
@Composable
internal fun ColorWayWheel(look: LookSettings, set: (LookSettings) -> Unit, which: Int, onSliders: () -> Unit) {
    val (y, h, c) = wayControls(which)
    Row(Modifier.fillMaxWidth().padding(top = 4.dp), verticalAlignment = Alignment.CenterVertically) {
        RextoneWheel(look[h], look[c], { hue, chroma -> set(look.with(h, hue.coerceIn(0f, 360f)).with(c, chroma)) }, Modifier.size(if (androidx.compose.ui.platform.LocalConfiguration.current.orientation == android.content.res.Configuration.ORIENTATION_LANDSCAPE) 104.dp else 150.dp),
            onReset = { set(look.with(h, h.default).with(c, c.default)) })
        Spacer(Modifier.width(12.dp))
        Column(Modifier.weight(1f)) {
            LookControlRow(look, set, y, "Luminance", 0.01f, 2, " %")
            Spacer(Modifier.height(6.dp))
            Row {
                ValueText("Hue", "%.0f°".format(look[h]))
                Spacer(Modifier.width(20.dp))
                ValueText("Chroma", "%.1f %%".format(look[c]))
            }
            Spacer(Modifier.height(4.dp))
            com.rawr.camera.ui.CaptureText("Sliders", color = CaptureColors.Accent, size = 11, modifier = Modifier.clickable(onClick = onSliders).padding(vertical = 6.dp).testTag(lookEditorTag("wheel_sliders")))
        }
    }
}

@Composable
private fun ValueText(label: String, value: String) {
    Column {
        com.rawr.camera.ui.CaptureText(label, color = com.rawr.camera.ui.LabelColor, size = 9)
        com.rawr.camera.ui.CaptureText(value, color = Color.White, size = 12)
    }
}
