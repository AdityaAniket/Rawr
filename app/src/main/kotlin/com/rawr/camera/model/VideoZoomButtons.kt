package com.rawr.camera.model

import com.rawr.camera.settings.model.DigitalZoomSettings

/**
 * Rawr 17U fork (Paulo, Dec 29): the 2x and 8.6x buttons in video without the in-sensor zoom (Settings > Video > 2x and 8.6x in
 * video): the 1x, and the tele at 100 mm, with 2x digital zoom. Less detail in 4K, but the camera focuses as on those lenses and
 * nothing stops between the 1x and its 2x. RAW video keeps the in-sensor zoom: its frames are stored whole.
 */
object VideoZoomButtons {
    const val ZOOM = 2f

    /** A pick that cannot be followed: the recording's zoom is fixed (Pinch while recording is off). Set by the activity. */
    @Volatile var refused: (() -> Unit)? = null

    /** The buttons are digital zoom now. */
    fun digital(state: CaptureUiState): Boolean =
        FixedIsz.on && state.captureMode == CaptureMode.Video && !DigitalZoomSettings.videoIszButtons.value && DigitalZoomSettings.enabled.value &&
            !com.rawr.camera.ui.DockLayout.edUi && com.rawr.camera.video.VideoCodecSettings.codec != com.rawr.camera.video.VideoCodecSettings.Codec.Raw

    /** The recording is built to follow the zoom. */
    fun followsWhileRecording(): Boolean =
        DigitalZoomSettings.whileRecording.value || com.rawr.camera.integration.GripSettings.liveVideoZoom

    /** The button's lens the zoom stands at, while they are digital zoom: "1x ISZ", "Tele ISZ" or null. */
    fun shown(state: CaptureUiState, zoom: Float = DigitalZoomSettings.zoomOf(state.selectedLensId)): String? {
        if (!digital(state) || kotlin.math.abs(zoom / ZOOM - 1f) > .01f) return null
        return state.capabilities.lenses.firstOrNull {
            FixedIsz.parent(it.id) == state.selectedLensId && (it.id == "1x ISZ" || state.teleZoomMm >= TeleOpticalZoom.MAX_MM)
        }?.id
    }

    private fun plain(asked: String?): String? = FixedIsz.parent(asked) ?: "Tele Normal".takeIf { FixedIsz.isMoving(asked) }

    /** The lens the buttons' digital zoom of [lens] is taken from; any other lens as it is. */
    fun lensUnder(lens: String?): String? = plain(lens) ?: lens

    /** What to do for a pick of [asked]: the lens to select (null: none, the one in use stays) and what it needs first. */
    data class Pick(val lens: String?, val zoom: Pair<String, Float>? = null, val teleMm: Int? = null, val refused: Boolean = false)

    fun pick(asked: String, state: CaptureUiState, recording: Boolean): Pick {
        if (!digital(state)) return Pick(asked)
        val fixed = recording && !followsWhileRecording()
        val parent = plain(asked)
        if (parent != null && state.capabilities.lenses.any { it.id == parent }) {
            if (fixed) return Pick(null, refused = asked != shown(state))
            return Pick(parent.takeIf { it != state.selectedLensId }, parent to ZOOM, TeleOpticalZoom.MAX_MM.takeIf { asked == "Tele ISZ" })
        }
        // The plain button of the lens its 2x was on: back to its own view.
        val was = kotlin.math.abs(DigitalZoomSettings.zoomOf(asked) / ZOOM - 1f) <= .01f
        if (fixed && shown(state) != null) return Pick(null, refused = true)  // the recording would keep the zoom on any lens
        return Pick(asked.takeIf { it != state.selectedLensId }, if (was) asked to 1f else null)
    }

    /** "2x Digital" while they are digital zoom, "2x ISZ" else. */
    fun label(name: String, digital: Boolean): String = if (digital && FixedIsz.isOne(name)) FixedIsz.label(name).replace("ISZ", "Digital") else name
}
