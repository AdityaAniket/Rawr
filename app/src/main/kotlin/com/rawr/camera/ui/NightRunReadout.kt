package com.rawr.camera.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.wrapContentSize
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableLongStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.rawr.camera.i18n.tr
import com.rawr.camera.model.CaptureControlLayout
import com.rawr.camera.model.LongExposureUiState
import com.rawr.camera.night.NightPlan
import com.rawr.camera.night.NightPlanner
import com.rawr.camera.night.NightRun
import kotlin.math.ceil

/**
 * Rawr 17U fork (Paulo, Dec 25): a NIGHT or LONG run on the capture screen. The row over the picture is gone while it
 * runs, so the whole picture shows (the trails building up); the time is a ring around the shutter and the figures stand
 * beside it, one countdown only.
 */
internal data class NightReadout(val count: String, val time: String?, val shot: String, val iso: String, val progress: Float)

/** A run is on and this layout shows it at the shutter (the compact rows; Classic's own row keeps the chips). */
@Composable
internal fun nightRunAtShutter(chosen: CaptureControlLayout): Boolean {
    val on by com.rawr.camera.night.NightSettings.modeOn.collectAsState()
    val run by NightRun.run.collectAsState()
    return on && run != null && DockLayout.effectiveLayout(chosen) == CaptureControlLayout.Compact
}

/**
 * What the run shows at [nowMs]. The time left is the camera's own ([exposure]: the spare frames and the readout are in
 * it) and the plan's until that is known; STAR TRAILS counts its real length, and up when it has no end.
 */
internal fun nightReadout(run: NightRun.Run, trails: NightRun.Trails?, exposure: LongExposureUiState, nowMs: Long): NightReadout {
    val s = run.shot
    val shot = NightPlanner.shotLabel(s)
    val iso = "ISO ${s.iso}"
    val elapsedS = ((nowMs - run.startedAtMs) / 1000.0).coerceAtLeast(0.0)
    val timed = exposure.active && !exposure.waiting && exposure.startMs >= run.startedAtMs - 1000L
    if (s.plan == NightPlan.StarTrails) {
        val frames = trails?.frames ?: 0
        if (run.stopping || trails?.finishing == true) return NightReadout("SAVING", null, shot, iso, 1f)
        if (s.frames <= 0) {
            val each = s.frameShutterS + NightPlanner.STAR_TRAILS_FRAME_GAP_S
            val p = if (timed) exposure.progressAt(nowMs) else ((elapsedS % each) / each).toFloat()
            return NightReadout("$frames", runClock(elapsedS), shot, iso, p)
        }
        val wall = NightPlanner.trailsWallS(s)
        return NightReadout("$frames/${s.frames}", leftClock(wall - elapsedS), shot, iso, (elapsedS / wall).toFloat().coerceIn(0f, 1f))
    }
    if (run.stopping || run.acquired) return NightReadout("MERGING", null, shot, iso, 1f)
    val p = if (timed) exposure.progressAt(nowMs) else (elapsedS / s.totalS.coerceAtLeast(.001)).toFloat().coerceIn(0f, 1f)
    val leftS = if (timed) (exposure.remainingMs(nowMs) ?: 0L) / 1000.0 else s.totalS - elapsedS
    val n = s.frames.coerceAtLeast(1)
    return NightReadout("${((p * n).toInt() + 1).coerceAtMost(n)}/$n", leftClock(leftS), shot, iso, p)
}

/** "33 s", "7:15"; null once there is nothing left to count. */
private fun leftClock(s: Double): String? = if (s < .3) null else runClock(s)

private fun runClock(s: Double): String {
    val whole = ceil(s)
    return if (whole < 60.0) "${whole.toInt()} s" else NightPlanner.durationLabel(whole)
}

@Composable
private fun rememberNightReadout(exposure: LongExposureUiState): NightReadout? {
    val run by NightRun.run.collectAsState()
    val trails by NightRun.trails.collectAsState()
    var now by remember { mutableLongStateOf(android.os.SystemClock.uptimeMillis()) }
    LaunchedEffect(run?.startedAtMs) {
        while (run != null) {
            now = android.os.SystemClock.uptimeMillis()
            kotlinx.coroutines.delay(200)
        }
    }
    // Never a clock older than the press.
    return run?.let { nightReadout(it, trails, exposure, maxOf(now, it.startedAtMs)) }
}

/** The run's ring around the shutter: a dim track, the part done in the accent; full while the photo is put together. */
@Composable
internal fun NightRunRing(exposure: LongExposureUiState, modifier: Modifier) {
    val r = rememberNightReadout(exposure) ?: return
    val accent = if (DockLayout.on) DockLayout.Accent else CaptureColors.Accent
    Canvas(modifier.testTag("night_ring")) {
        val stroke = 4.dp.toPx()
        val at = Offset(stroke / 2f, stroke / 2f)
        val arc = Size(size.width - stroke, size.height - stroke)
        drawArc(Color.White.copy(alpha = .22f), 0f, 360f, false, at, arc, style = Stroke(stroke))
        drawArc(accent, -90f, 360f * r.progress, false, at, arc, style = Stroke(stroke))
    }
}

/** The run's figures, in the place of the Fn and LOOK keys. [narrow]: beside the picture, or turned: a line each.
 * [over] the picture: on a small dark pad, as a bright one washed the accent and the grey out (Paulo, Dec 25). */
@Composable
internal fun NightRunFigures(exposure: LongExposureUiState, narrow: Boolean, modifier: Modifier = Modifier, over: Boolean = false) {
    val r = rememberNightReadout(exposure) ?: return
    val accent = if (DockLayout.on) DockLayout.AccentText else CaptureColors.Accent
    val small = if (narrow) 10.5.sp else 12.sp
    val style = androidx.compose.material3.LocalTextStyle.current.merge(androidx.compose.ui.text.TextStyle(
        fontFamily = CaptureMono, fontWeight = FontWeight.SemiBold,
        shadow = androidx.compose.ui.graphics.Shadow(Color.Black, blurRadius = 7f)))
    Column(
        modifier.then(if (narrow) Modifier.wrapContentSize(unbounded = true) else Modifier).uprightWhenKept()
            .then(if (over) Modifier.background(Color.Black.copy(alpha = .5f), RoundedCornerShape(10.dp)).padding(horizontal = 7.dp, vertical = 3.dp) else Modifier)
            .testTag("night_figures"),
        horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.spacedBy(1.dp)
    ) {
        if (narrow) {
            Text(tr(r.count), color = accent, fontSize = 12.sp, lineHeight = 14.sp, maxLines = 1, softWrap = false, style = style)
            r.time?.let { Text(it, color = accent, fontSize = 12.sp, lineHeight = 14.sp, maxLines = 1, softWrap = false, style = style) }
        } else Text(tr(r.count) + (r.time?.let { " · $it" } ?: ""), color = accent, fontSize = 13.5.sp, lineHeight = 17.sp,
            maxLines = 1, softWrap = false, style = style)
        Text(r.shot, color = Color.White, fontSize = small, lineHeight = 15.sp, maxLines = 1, softWrap = false, style = style)
        Text(r.iso, color = if (over) Color.White else Color(0xFFB9BCC2), fontSize = small, lineHeight = 15.sp, maxLines = 1, softWrap = false, style = style)
    }
}
