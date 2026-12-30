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

    fun of(id: String): String? = if (id == "view" && DockLayout.on) VIEW_OPTIONS else texts[id]

    private const val VIEW_OPTIONS = "VIEW: exposure, focus peaking, false colour and scopes. A swipe down from the top of the picture opens it too."

    /** What a choice in a key's tray does ([DockTray]): its own text, else the key's; null when there is none. */
    fun choice(tray: DockTray.Spec, item: DockTray.Item): String? = when (tray.id) {
        "drive" -> drive[item.tag.removePrefix("drive_")]
        "codec" -> codec[item.value.uppercase()]
        "timer_auto_trigger" -> auto[item.label]
        else -> when {
            item.tag.startsWith("meter_") || item.tag.startsWith("metering_") ->
                com.rawr.camera.settings.model.RawrMetering.entries.firstOrNull { it.name == item.tag.substringAfter('_') }?.help
            tray.id.startsWith("lens_") || tray.id.startsWith("flow_lens_") -> variant(item.value + " " + item.label)
            else -> null
        }
    } ?: tray.help ?: trayKeys.entries.firstOrNull { tray.id.startsWith(it.key) }?.let { of(it.value) }
        ?: if (tray.id.startsWith("dcp_")) DCP else chipHelp(tray.id, tray.title)

    private val trayKeys = linkedMapOf("format_topbar_video" to "aspect", "format_" to "format",
        "video_res" to "res", "video_fps" to "fps", "file_format" to "file", "timer_auto" to "timer")

    /** A lens's variant, by what its name says ("1x 50MP Q", "23mm DCG4"). */
    internal fun variant(name: String): String {
        val n = name.uppercase()
        return when {
            "ISZ" in n -> ISZ
            "DCG" in n || "DSG" in n -> DCG
            n.trim().split(' ').drop(1).firstOrNull()?.startsWith("50MP") == true -> MP50
            "NORMAL" in n -> NORMAL
            else -> VARIANTS
        }
    }

    private const val COMBINE = "DOUBLE lays two photos over each other, as film exposed twice; DIPTYCH puts the middle half of " +
        "each side by side, as a half-frame camera. Both are made from the RAW. Change it with DRIVE."
    private val drive = mapOf(
        "SINGLE" to "SINGLE: one photo for each tap.",
        "BURST" to "BURST: a tap takes a run of RAW frames into one file. A long press on DRIVE opens them.",
        "INTERVAL" to "INTERVAL: a RAW frame every few seconds, for time-lapses and trails.",
        "BRACKET" to "BRACKET: the same photo at several exposures, to merge into one with more range.",
        "DOUBLE" to COMBINE,
        "DIPTYCH" to COMBINE
    )
    private val codec = mapOf(
        "HEVC" to "HEVC: small files that play on most devices. The one for most videos.",
        "HDR10" to "HDR10: HEVC with brighter highlights on HDR screens (PQ).",
        "DV" to "DV: Dolby Vision, HDR video with HLG.",
        "APV" to "APV: light compression and large files, for editing and grading.",
        "RAW" to "RAW: the sensor's own data, to develop later. Very large files."
    )
    private val auto = mapOf(
        "Motion" to "Motion: takes the photo when something moves. LOW needs more movement, HIGH reacts to less.",
        "Lightning" to "Lightning: takes the photo at a sudden flash of light. LOW needs a stronger flash, HIGH reacts to weaker ones."
    )
    private const val DCP = "DCP: the lens's colour profile. DEFAULT is the camera's own colour."
    private const val NORMAL = "Normal: 12 MP, light and quick. The one for most photos."
    private const val MP50 = "50MP: the sensor's full detail, in larger files. Best with plenty of light."
    private const val DCG = "DCG / DSG: the sensor reads the light at two gains, for cleaner shadows."
    private const val ISZ = "ISZ: only the middle of the sensor, at its full detail: closer without digital zoom."
    private const val VARIANTS = "The ways this lens can shoot. Settings > Lenses shows the setup of each one."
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
