package com.rawr.camera.ui

import androidx.compose.material3.LocalTextStyle
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.compositionLocalOf
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Shadow
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.graphics.lerp
import androidx.compose.ui.input.pointer.PointerEventPass
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.semantics.clearAndSetSemantics
import androidx.compose.ui.text.TextStyle

/**
 * Rawr 17U fork (asked for by iG0Lka: in 16:9 the solid keys hide what is behind them): how solid the relief keys here
 * are, 0 to 1. 1 everywhere but where the picture runs under the controls (Settings > Controls over the picture > Buttons).
 */
internal val LocalKeysAlpha = compositionLocalOf { 1f }

/** The controls in [content] sit [over] the picture: their keys take the chosen darkness and their text a shadow. */
@Composable
internal fun KeysOverPicture(over: Boolean, content: @Composable () -> Unit) {
    val alpha = if (over && DockLayout.on) DockLayout.buttons else 1f
    val base = LocalTextStyle.current
    val style = if (alpha >= 1f) base
        else base.merge(TextStyle(shadow = Shadow(Color.Black.copy(alpha = 1f - .4f * alpha), blurRadius = 7f)))
    CompositionLocalProvider(LocalKeysAlpha provides alpha, LocalTextStyle provides style, content = content)
}

/** A grey text's colour: as it is on a solid key, near white as the key clears (grey is lost on a bright picture). */
@Composable
internal fun overPicture(color: Color): Color = lerp(Color(0xFFF2F3F5), color, LocalKeysAlpha.current)

/** The least a sheet or a tray keeps of its backing: its choices are read there, small, over whatever is behind. */
private const val SHEET_FLOOR = .35f

/** The backing of a sheet over the picture that is [solid] with solid keys: it clears with them, down to the floor. */
internal fun sheetAlpha(solid: Float, keys: Float): Float =
    if (solid <= SHEET_FLOOR) solid else SHEET_FLOOR + (solid - SHEET_FLOOR) * keys

/** Out of sight and out of touch, its room kept. */
internal fun Modifier.goneIf(gone: Boolean): Modifier = if (!gone) this else this
    .graphicsLayer { alpha = 0f }
    .pointerInput(Unit) {
        awaitPointerEventScope { while (true) awaitPointerEvent(PointerEventPass.Initial).changes.forEach { it.consume() } }
    }
    .clearAndSetSemantics { }
