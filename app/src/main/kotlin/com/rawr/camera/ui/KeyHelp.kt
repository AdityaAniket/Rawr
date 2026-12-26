package com.rawr.camera.ui

import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.layout.Box
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.input.pointer.PointerEventPass
import androidx.compose.ui.input.pointer.pointerInput

/**
 * Rawr 17U fork (Paulo, Dec 23): what the capture screen's keys do, shown with a long press. Only the keys whose long
 * press had no use; the others are listed in Settings > Display & Control > Long press on the keys.
 */
internal object KeyHelp {
    private val texts = mapOf(
        "res" to "RES: the size of the video. 1080p, 4K, or OPEN for the whole 4:3 sensor, to reframe later. RAW video is always OPEN.",
        "aspect" to "FORMAT: the shape the video is cropped to, as the viewfinder shows it. RAW video keeps the whole frame.",
        "fps" to "FPS: frames per second. 24 looks like cinema, 30 is the common choice, 60 is smoother and can be slowed down.",
        "log" to "LOG: a flat picture that keeps more range, to be graded later. The film is left out.",
        "file" to "FILE: what each photo saves. DNG is the RAW, to edit later; JPEG is ready to share; BOTH saves the two. The 200 MP lens saves DNG only.",
        "format" to "FORMAT: the shape of the photo. Only the JPEG is cropped; the DNG keeps the whole frame.",
        "timer" to "TIMER: a delay before the photo or the recording. In Photo, AUTO takes the photo by itself when something moves or flashes.",
        "torch" to "TORCH: a light that stays on while you film.",
        "flash" to "FLASH: a tap changes it. OFF, AUTO in dim light, ON for every photo, or TORCH, a light that stays on.",
        "wb" to "WB: the colour of the light. Auto measures it; or pick a light, or set it by hand.",
        "view" to "VIEW: focus peaking, false colour, scopes, and which controls show over the picture.",
        "setup" to "SETUP: opens Settings.",
        "edit" to "EDIT: move keys between the two rows, hide them or change their order. A tap on DONE ends it.",
        "reset" to "RESET: puts this mode's keys back as they came."
    )

    fun of(id: String): String? = texts[id]
}

/** [content] with [text] shown on a long press; the press is then taken from the key, so it does not also tap. */
@Composable
internal fun ExplainOnHold(text: String, content: @Composable () -> Unit) {
    val show by rememberUpdatedState(rememberControlHelp())
    Box(
        Modifier.pointerInput(text) {
            awaitEachGesture {
                // The initial pass: seen before the key itself, also when the key is greyed out.
                val down = awaitFirstDown(requireUnconsumed = false, pass = PointerEventPass.Initial)
                val ended = withTimeoutOrNull(viewConfiguration.longPressTimeoutMillis) {
                    while (true) {
                        val change = awaitPointerEvent(PointerEventPass.Initial).changes.firstOrNull { it.id == down.id }
                        if (change == null || !change.pressed ||
                            (change.position - down.position).getDistance() > viewConfiguration.touchSlop
                        ) break
                    }
                    true
                }
                if (ended == null) {
                    show(text)
                    do {
                        val event = awaitPointerEvent(PointerEventPass.Initial)
                        event.changes.forEach { it.consume() }
                    } while (event.changes.any { it.pressed })
                }
            }
        },
        contentAlignment = Alignment.Center
    ) { content() }
}
