package com.rawr.camera.settings.ui

import android.graphics.Bitmap
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.unit.dp
import com.rawr.camera.ui.CaptureColors
import com.rawr.camera.ui.CaptureDimens
import com.rawr.camera.ui.CaptureText
import com.rawr.camera.ui.MutedLabelColor

/** What the viewer needs to draw the scope: which one (0 off, 1 waveform, 2 vectorscope), the waveform mode, and its size. */
internal class RextoneScopeUi(
    val kind: Int, val wave: WaveMode, val expanded: Boolean, val nextWave: () -> Unit, val toggleExpanded: () -> Unit
) {
    /** The renderer's scope number: 1 luma, 2 RGB, 3 parade, 4 vectorscope; 0 when off. */
    val renderer: Int get() = when (kind) { 1 -> wave.ordinal + 1; 2 -> 4; else -> 0 }
}

/** Waveform drawings, as in the viewfinder: luma, the three colours overlaid, or side by side (parade). */
internal enum class WaveMode(val label: String) { Luma("LUMA"), Rgb("RGB"), Parade("PARADE") }

/**
 * A scope over the picture, drawn by the renderer's GPU scopes (the same measurement and drawing as the viewfinder, on
 * the full preview). The card grows when tapped; the waveform card has a chip that steps through the modes.
 */
@Composable
internal fun RextoneScopeCard(scope: RextoneScopeUi, picture: Bitmap?, modifier: Modifier = Modifier) {
    val shape = RoundedCornerShape(9.dp)
    val box = when {
        scope.kind == 2 && scope.expanded -> Modifier.size(280.dp)
        scope.kind == 2 -> Modifier.size(CaptureDimens.ScopeCompactHeight)
        scope.expanded -> Modifier.size(width = 340.dp, height = 255.dp)
        else -> Modifier.size(CaptureDimens.ScopeCompactWidth, CaptureDimens.ScopeCompactHeight)
    }
    Box(modifier.then(box).clip(shape).background(CaptureColors.Panel.copy(alpha = .94f))
        .border(1.dp, Color.White.copy(alpha = .10f), shape).clickable(onClick = scope.toggleExpanded)
        .testTag("settings_row_Rextone_scope_card")) {
        picture?.let { Image(it.asImageBitmap(), "Scope", Modifier.fillMaxSize(), contentScale = ContentScale.Fit, filterQuality = androidx.compose.ui.graphics.FilterQuality.High) }
        CaptureText(if (scope.kind == 2) "VECTORSCOPE" else "WAVEFORM", color = MutedLabelColor, size = 8, modifier = Modifier.align(Alignment.TopStart).padding(7.dp))
        if (scope.kind == 1) {
            Box(Modifier.align(Alignment.TopEnd).clickable(onClick = scope.nextWave).padding(horizontal = 7.dp, vertical = 5.dp)
                .testTag("settings_row_Rextone_scope_mode")) {
                CaptureText(scope.wave.label, color = CaptureColors.Accent, size = 8)
            }
        }
    }
}
