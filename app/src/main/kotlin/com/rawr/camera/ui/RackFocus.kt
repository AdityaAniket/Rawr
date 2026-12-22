package com.rawr.camera.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.rawr.camera.architecture.CaptureDispatch
import com.rawr.camera.architecture.SetManualFocus
import com.rawr.camera.model.CaptureMode
import com.rawr.camera.model.CaptureUiState
import com.rawr.camera.model.FocusMode
import kotlinx.coroutines.delay

/**
 * Rawr 17U fork: RACK FOCUS, in video with MF. A and B keep two focus positions (a tap on each stores where the
 * focus is now); the third key glides the focus to the other one, smoothly (a long press opens the times to pick:
 * 1, 2, 4, 6 or 10 s). Works while recording. The points are forgotten when the lens changes.
 */
internal object RackFocusState {
    var a by mutableStateOf<Float?>(null)
    var b by mutableStateOf<Float?>(null)
    var seconds by mutableStateOf(2)
    var lensId by mutableStateOf<String?>(null)
    /** The glide running: from, to, its start (nanoTime); null = none. */
    var run by mutableStateOf<Triple<Float, Float, Long>?>(null)
}

private val Durations = listOf(1, 2, 4, 6, 10)

@OptIn(androidx.compose.foundation.ExperimentalFoundationApi::class)
@Composable
internal fun RackFocusBar(state: CaptureUiState, dispatch: CaptureDispatch, modifier: Modifier) {
    val shown = state.captureMode == CaptureMode.Video && state.focus.mode == FocusMode.Mf &&
        state.capabilities.manualFocus.supported
    val haptics = LocalCaptureHaptics.current
    val lens = state.selectedLensId
    LaunchedEffect(lens) {
        if (RackFocusState.lensId != lens) {
            RackFocusState.lensId = lens
            RackFocusState.a = null
            RackFocusState.b = null
            RackFocusState.run = null
        }
    }
    val latestDispatch by rememberUpdatedState(dispatch)
    val run = RackFocusState.run
    LaunchedEffect(run) {
        val (from, to, start) = run ?: return@LaunchedEffect
        val totalNs = RackFocusState.seconds * 1_000_000_000L
        android.util.Log.i("RawrRack", String.format(java.util.Locale.US, "RACK_FOCUS_START from=%.3f to=%.3f ms=%d", from, to, totalNs / 1_000_000))
        while (true) {
            val t = ((System.nanoTime() - start).toDouble() / totalNs).coerceIn(0.0, 1.0).toFloat()
            // Ease in and out, as a focus puller's hand starts and stops.
            val eased = t * t * (3f - 2f * t)
            latestDispatch(SetManualFocus(from + (to - from) * eased))
            if (t >= 1f) break
            delay(33)
        }
        android.util.Log.i("RawrRack", String.format(java.util.Locale.US, "RACK_FOCUS_END to=%.3f", to))
        RackFocusState.run = null
    }
    if (!shown) return
    var timesOpen by androidx.compose.runtime.remember { mutableStateOf(false) }
    val rackTimes = {
        Durations.map { s -> ChoiceItem("${s}s", "Glide", s == RackFocusState.seconds, "rack_time_$s") { RackFocusState.seconds = s } }
    }
    val now = state.focus.mfNormalized
    val a = RackFocusState.a
    val b = RackFocusState.b
    Box(modifier) {
        Column(
            Modifier.align(Alignment.CenterStart).padding(start = 8.dp),
            verticalArrangement = Arrangement.spacedBy(6.dp)
        ) {
            RackKey(if (a != null) "A ●" else "A", a != null, "rack_focus_a",
                onClick = { haptics.selection(); RackFocusState.a = now }, onLongClick = { RackFocusState.a = null })
            RackKey(if (b != null) "B ●" else "B", b != null, "rack_focus_b",
                onClick = { haptics.selection(); RackFocusState.b = now }, onLongClick = { RackFocusState.b = null })
            val ready = a != null && b != null
            RackKey("⇄ ${RackFocusState.seconds}s", ready && RackFocusState.run == null, "rack_focus_go",
                onClick = {
                    if (a != null && b != null && RackFocusState.run == null) {
                        haptics.selection()
                        // To whichever point is farther from where the focus is now.
                        val to = if (kotlin.math.abs(now - a) > kotlin.math.abs(now - b)) a else b
                        RackFocusState.run = Triple(now, to, System.nanoTime())
                    }
                },
                onLongClick = {
                    haptics.longPress()
                    // Dec 19: the times open to pick from (Choices.kt), not stepped.
                    if (openChoices("rack_time", "RACK", rackTimes())) timesOpen = true
                })
            ChoiceMenu(timesOpen, { timesOpen = false }, "RACK", rackTimes(), state.orientation)
        }
    }
}

@OptIn(androidx.compose.foundation.ExperimentalFoundationApi::class)
@Composable
private fun RackKey(label: String, lit: Boolean, tag: String, onClick: () -> Unit, onLongClick: () -> Unit) {
    Text(
        label,
        color = if (lit) CaptureColors.Accent else Color.White,
        fontFamily = CaptureMono,
        fontSize = 13.sp,
        fontWeight = FontWeight.SemiBold,
        textAlign = TextAlign.Center,
        style = ViewfinderTextStyle,
        // Drawn like the app's other keys (the AF key, the parameter chips): a dark rounded key with an outline,
        // so it reads as a key over any picture (Dec 19: as bare text it was lost over a dark corner).
        modifier = Modifier
            .clip(RoundedCornerShape(10.dp))
            .background(Color(0xE61E1E1E))
            .border(1.dp, if (lit) CaptureColors.Accent else CaptureColors.Outline, RoundedCornerShape(10.dp))
            .combinedClickable(onClick = onClick, onLongClick = onLongClick)
            .widthIn(min = 56.dp)
            .padding(horizontal = 10.dp, vertical = 10.dp)
            .testTag(tag)
    )
}
