package com.rawr.camera.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableDoubleStateOf
import androidx.compose.runtime.mutableLongStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.draw.drawWithContent
import androidx.compose.ui.graphics.drawscope.clipRect
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.graphics.nativeCanvas
import androidx.compose.ui.graphics.toArgb
import androidx.compose.ui.input.pointer.PointerEventPass
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.input.pointer.positionChangeIgnoreConsumed
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntRect
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.LayoutDirection
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.window.Popup
import androidx.compose.ui.window.PopupPositionProvider
import androidx.compose.ui.window.PopupProperties
import kotlin.math.abs
import kotlin.math.cos
import kotlin.math.log2
import kotlin.math.pow
import kotlin.math.sin

/** Where the stock-style zoom stands: the zoom against the 23 mm main camera, its range, and each optic's own zoom. */
data class ZoomSpan(val zoom: Double, val low: Double, val high: Double, val marks: List<Double>)

/**
 * Rawr 17U fork, mikebilly (Dec 14): the zoom dial, as on the stock camera and the iPhone. A sideways drag on the lens
 * buttons opens an arc above them, 0.6x to 120x on a log scale under a fixed mark; the scale follows the finger (drag
 * left to zoom in, like a lens ring) across every optic: the lens changes at each optic's own zoom, the tele's optics
 * move from 75 to 100 mm, digital zoom does the rest (MainActivity's stock zoom, shared with the grip's lever and the
 * Leitzphone ring). The frames ease toward each new zoom (camera/DigitalZoom.h). It fades a moment after the finger
 * lifts. MainActivity registers the zoom while it is started.
 */
object ZoomDialBridge {
    @Volatile var zoomBy: ((Double) -> Unit)? = null
    @Volatile var span: (() -> ZoomSpan?)? = null
    /** The finger left the dial. */
    @Volatile var settle: (() -> Unit)? = null
}

object ZoomDialState {
    var open by mutableStateOf(false)
    var dragging by mutableStateOf(false)
    var zoom by mutableDoubleStateOf(1.0)
    var low by mutableDoubleStateOf(0.6)
    var high by mutableDoubleStateOf(120.0)
    var marks by mutableStateOf(listOf<Double>())
    var touchedAt by mutableLongStateOf(0L)

    fun refresh() {
        val s = ZoomDialBridge.span?.invoke() ?: return
        zoom = s.zoom
        low = s.low
        high = s.high
        marks = s.marks
    }
}

/** Dial travel: one doubling of the zoom per this much drag. */
private val OctaveDp = 56.dp
private const val HideAfterMs = 1200L

/**
 * The gesture on the lens buttons: a tap still picks a lens (nothing is consumed until the finger moves sideways past
 * the touch slop); a sideways drag opens the dial and zooms, and the row does not scroll or click. [onPan]: a row too long for
 * the screen, moved by that many pixels with two fingers (Paulo, Dec 27: one finger always zooms).
 */
fun Modifier.zoomDialDrag(enabled: Boolean, onPan: ((Float) -> Unit)? = null, onDetent: () -> Unit): Modifier = if (!enabled) this else
    this.pointerInput(Unit) {
        val octavePx = OctaveDp.toPx()
        awaitPointerEventScope {
            while (true) {
                val down = awaitPointerEvent(PointerEventPass.Initial)
                val first = down.changes.firstOrNull { it.pressed } ?: continue
                if (ZoomDialBridge.zoomBy == null) continue
                var travel = 0f
                var active = false
                var panning = false  // two fingers: until the last one lifts
                var pointer = first.id
                try { while (true) {
                    val event = awaitPointerEvent(PointerEventPass.Initial)
                    if (onPan != null && !active) {
                        val down2 = event.changes.filter { it.pressed }
                        if (down2.size >= 2) panning = true
                        if (panning) {
                            if (down2.isEmpty()) { event.changes.forEach { it.consume() }; break }
                            onPan(down2.map { it.positionChangeIgnoreConsumed().x }.average().toFloat())
                            event.changes.forEach { it.consume() }
                            continue
                        }
                    }
                    val change = event.changes.firstOrNull { it.id == pointer } ?: event.changes.firstOrNull()
                    if (change == null || !change.pressed) break
                    pointer = change.id
                    // Also when consumed: while recording with the controls hidden, the screen takes the first swipe to bring
                    // them back (ClassicCaptureLayout), and the dial did not open until the next one (Paulo, Dec 28).
                    val dx = change.positionChangeIgnoreConsumed().x
                    if (!active) {
                        travel += dx
                        if (abs(travel) > viewConfiguration.touchSlop) {
                            active = true
                            ZoomDialState.refresh()
                            ZoomDialState.open = true
                            ZoomDialState.dragging = true
                        }
                    }
                    if (active) {
                        val before = ZoomDialState.zoom
                        ZoomDialBridge.zoomBy?.invoke(2.0.pow(-dx / octavePx.toDouble()))
                        ZoomDialState.refresh()
                        ZoomDialState.touchedAt = android.os.SystemClock.uptimeMillis()
                        val after = ZoomDialState.zoom
                        // A click at each optic and at both ends.
                        val crossed = ZoomDialState.marks.any { m -> (before - m) * (after - m) < 0.0 || after == m && before != m } ||
                            (after <= ZoomDialState.low && before > ZoomDialState.low) ||
                            (after >= ZoomDialState.high && before < ZoomDialState.high)
                        if (crossed) onDetent()
                        event.changes.forEach { it.consume() }
                    }
                } } finally {
                    // Also when the gesture is cancelled (the row left the screen): the dial must still fade.
                    if (active) {
                        ZoomDialBridge.settle?.invoke()
                        ZoomDialState.refresh()
                        ZoomDialState.dragging = false
                        ZoomDialState.touchedAt = android.os.SystemClock.uptimeMillis()
                    }
                }
            }
        }
    }

/** The arc, shown above its anchor (the lens buttons) across the screen while the dial is in use. */
@Composable
fun ZoomDialPopup() {
    if (PanelPlace.sideways) return  // along the picture's foot as held there (ZoomDialInPlace)
    if (!ZoomDialState.open) return
    ZoomDialHides()
    val heightPx = with(LocalDensity.current) { DialHeight.roundToPx() }
    val gapPx = with(LocalDensity.current) { 6.dp.roundToPx() }
    val provider = androidx.compose.runtime.remember(heightPx, gapPx) {
        object : PopupPositionProvider {
            override fun calculatePosition(
                anchorBounds: IntRect, windowSize: IntSize, layoutDirection: LayoutDirection, popupContentSize: IntSize
            ) = IntOffset((windowSize.width - popupContentSize.width) / 2, anchorBounds.top - heightPx - gapPx)
        }
    }
    Popup(popupPositionProvider = provider, properties = PopupProperties(focusable = false, clippingEnabled = false)) {
        ZoomDial(
            ZoomDialState.zoom, ZoomDialState.low, ZoomDialState.high, ZoomDialState.marks,
            Modifier.width(LocalConfiguration.current.screenWidthDp.dp).height(DialHeight)
        )
    }
}

/**
 * Held sideways, the dial along the picture's foot, turned with the phone (a popup does not turn: the scale ran up and down
 * under a finger moving sideways, Paulo, Dec 28), and the zoom over it (the picture's own chip is under the panel's edge).
 */
@Composable
internal fun ZoomDialInPlace(
    modifier: Modifier = Modifier,
    /** The end by the shutter that is behind the controls: the scale is not drawn there. */
    covered: androidx.compose.ui.unit.Dp = 0.dp
) {
    if (!ZoomDialState.open) return
    ZoomDialHides()
    Box(modifier.height(DialHeight)) {
        ZoomDial(ZoomDialState.zoom, ZoomDialState.low, ZoomDialState.high, ZoomDialState.marks,
            Modifier.fillMaxWidth().height(DialHeight).drawWithContent {
                val end = DeviceLandscapeSide.turnDegrees > 0f
                clipRect(left = if (end) 0f else covered.toPx(), right = size.width - if (end) covered.toPx() else 0f) {
                    this@drawWithContent.drawContent()
                }
            })
        androidx.compose.material3.Text(
            formatZoom(ZoomDialState.zoom), color = CaptureFlat.text, fontFamily = CaptureMono,
            fontWeight = androidx.compose.ui.text.font.FontWeight.SemiBold, fontSize = 16.sp,
            modifier = Modifier.align(androidx.compose.ui.Alignment.TopCenter).padding(top = 14.dp).flatSheet(CapturePalette.shape(14.dp))
                .testTag("zoom_dial_value").padding(horizontal = 14.dp, vertical = 5.dp)
        )
    }
}

/**
 * What is open at the picture's foot, held sideways: out of sight and of reach while the dial is there, and back after it. The
 * lens filter's row stood over the dial, under its value, on the lenses with two rows (Paulo, Dec 28).
 */
internal fun Modifier.underZoomDial(): Modifier = graphicsLayer { if (hiddenByDial()) alpha = 0f }
    .pointerInput(Unit) {
        awaitPointerEventScope {
            while (true) {
                val event = awaitPointerEvent(PointerEventPass.Initial)
                if (hiddenByDial()) event.changes.forEach { it.consume() }
            }
        }
    }

private fun hiddenByDial() = PanelPlace.sideways && ZoomDialState.open

@Composable
private fun ZoomDialHides() {
    LaunchedEffect(ZoomDialState.dragging, ZoomDialState.touchedAt) {
        if (!ZoomDialState.dragging) {
            kotlinx.coroutines.delay(HideAfterMs)
            if (!ZoomDialState.dragging) ZoomDialState.open = false
        }
    }
}

private val DialHeight = 96.dp

/** The scale: log zoom along an arc, the current zoom under the mark, labels at round values and optics. In the theme's accent: the mark, the optics. The value itself is on the picture (CaptureViewfinder). */
@Composable
fun ZoomDial(zoom: Double, low: Double, high: Double, marks: List<Double>, modifier: Modifier = Modifier) {
    val label = formatZoom(zoom)
    val accent = DockLayout.Accent
    Box(modifier.testTag(CaptureTestTags.ZOOM_DIAL).semantics { contentDescription = "Zoom $label" }) {
        Canvas(Modifier.fillMaxWidth().height(DialHeight)) {
            val octavePx = OctaveDp.toPx()
            // A circle much wider than the screen: the visible part is a gentle arc, so that the labels at its ends
            // stay above the lens buttons.
            val radius = size.width * 3f
            val centre = Offset(size.width / 2f, size.height * 0.62f + radius)
            val radPerOctave = octavePx / radius
            val angleOf = { z: Double -> (log2(z / zoom) * radPerOctave).toFloat() }  // 0 = the mark, + = right
            val point = { a: Float, r: Float -> Offset(centre.x + r * sin(a), centre.y - r * cos(a)) }
            val maxAngle = (size.width / 2f + 12.dp.toPx()) / radius
            // Its own dark ground, over the exposure values below it (they showed through the scale).
            val top = centre.y - radius - 3.dp.toPx()
            drawRect(Color(0xFF101012), topLeft = Offset(0f, top), size = Size(size.width, size.height - top))
            // Ticks: 10 per octave, and a longer one at each label: round zooms and the optics.
            val labels = (listOf(0.6, 1.0, 2.0, 5.0, 10.0, 20.0, 50.0, 100.0, 120.0) + marks).distinct()
            val paint = android.graphics.Paint().apply {
                isAntiAlias = true
                textAlign = android.graphics.Paint.Align.CENTER
                textSize = 11.dp.toPx()
                typeface = android.graphics.Typeface.MONOSPACE
            }
            var step = 0
            var z = low
            while (z <= high * 1.0001) {
                val a = angleOf(z)
                if (abs(a) <= maxAngle) {
                    drawLine(Color.White.copy(alpha = .45f), point(a, radius), point(a, radius - 7.dp.toPx()),
                        strokeWidth = 1.dp.toPx())
                }
                step++
                z = low * 2.0.pow(step / 10.0)
            }
            // Where two do not fit side by side, the optics and the ends stay (100x under 120x: Paulo, Dec 28).
            val written = labelsThatFit(labels.filter { it >= low * 0.999 && it <= high * 1.001 }, marks)
            for (v in labels) {
                if (v < low * 0.999 || v > high * 1.001) continue
                val a = angleOf(v)
                if (abs(a) > maxAngle) continue
                val optic = marks.any { abs(it - v) < 1e-6 }
                drawLine(Color.White.copy(alpha = .9f), point(a, radius), point(a, radius - 12.dp.toPx()),
                    strokeWidth = 1.5.dp.toPx())
                val p = point(a, radius - 21.dp.toPx())
                if (p.y + 4.dp.toPx() > size.height || v !in written) continue
                paint.color = (if (optic) DockLayout.AccentText else Color.White).toArgb()
                drawContext.canvas.nativeCanvas.drawText(formatZoom(v), p.x, p.y + 4.dp.toPx(), paint)
                if (optic) drawCircle(accent, 2.dp.toPx(), point(a, radius + 5.dp.toPx()))
            }
            drawLine(accent, point(0f, radius + 2.dp.toPx()), point(0f, radius - 16.dp.toPx()), strokeWidth = 2.dp.toPx())
        }
    }
}

/** Of the dial's labels, those written: the optics first, then the ends, then the round values, each at least 30 dp from the others. */
internal fun labelsThatFit(labels: List<Double>, marks: List<Double>): Set<Double> {
    val out = LinkedHashSet<Double>()
    val ends = setOf(labels.minOrNull(), labels.maxOrNull())
    labels.sortedBy { v -> if (marks.any { abs(it - v) < 1e-6 }) 0 else if (v in ends) 1 else 2 }
        .forEach { v -> if (out.none { abs(log2(it / v)) * OctaveDp.value < 30f }) out.add(v) }
    return out
}

fun formatZoom(z: Double): String =
    if (z < 9.95) "%.1fx".format(java.util.Locale.ROOT, z).replace(".0x", "x")
    else "%.0fx".format(java.util.Locale.ROOT, z)
