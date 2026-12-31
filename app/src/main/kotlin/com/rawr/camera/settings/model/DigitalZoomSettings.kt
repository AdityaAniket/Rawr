package com.rawr.camera.settings.model

import android.content.Context
import android.content.SharedPreferences
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow

/**
 * Rawr 17U fork: digital zoom, GCam style. A pinch on the viewfinder crops the lens in use from 1x to 28x; there is
 * no switch to another lens. The app does it all (camera/DigitalZoom.h): the viewfinder shows the centre window, the
 * JPEG is that window scaled back to full size; the DNG stays the whole frame, uncropped (only its EXIF records the
 * zoom), so it works the same on every phone. Video (HEVC / APV) records the zoom set before the recording
 * (VideoCrop.h videoZoomRect); RAW video stays whole. Each lens keeps its own zoom until the app closes.
 * Settings > Capture > "Pinch to zoom" turns the gesture off (and the zoom with it); kept across launches.
 */
object DigitalZoomSettings {
    const val MAX = 28.1f

    private var prefs: SharedPreferences? = null
    private val enabledFlow = MutableStateFlow(true)
    val enabled: StateFlow<Boolean> = enabledFlow.asStateFlow()

    // Pinch while a HEVC / APV video records (Paulo, Dec 6): the recording is then built to follow the zoom, as with the
    // grip's "Zoom while recording" (no gyro stabilisation; the 4K60 fast path only at 1x). Off by default.
    private val whileRecordingFlow = MutableStateFlow(false)
    val whileRecording: StateFlow<Boolean> = whileRecordingFlow.asStateFlow()

    // The in-sensor zoom by itself in video (model/AutoIsz.kt), as in Steve's patch v70: off by default, each switch is a short
    // stop in the picture.
    private val videoIszFlow = MutableStateFlow(false)
    val videoIsz: StateFlow<Boolean> = videoIszFlow.asStateFlow()

    // What the 2x and 8.6x buttons are in video (Paulo, Dec 29): the in-sensor zoom, or the 1x and the tele with digital zoom
    // (model/VideoZoomButtons.kt). Digital zoom by default since Dec 31 (Paulo): the focus follows by itself.
    private val videoIszButtonsFlow = MutableStateFlow(false)
    val videoIszButtons: StateFlow<Boolean> = videoIszButtonsFlow.asStateFlow()

    private val zoomsFlow = MutableStateFlow<Map<String, Float>>(emptyMap())
    /** Zoom per lens id; a lens that is not in the map is at 1x. */
    val zooms: StateFlow<Map<String, Float>> = zoomsFlow.asStateFlow()

    fun load(context: Context) {
        if (prefs != null) return
        val p = context.applicationContext.getSharedPreferences("rawr_digital_zoom", Context.MODE_PRIVATE)
        prefs = p
        enabledFlow.value = p.getBoolean("pinch", true)
        whileRecordingFlow.value = p.getBoolean("pinch_recording", false)
        videoIszFlow.value = p.getBoolean("video_isz", false)
        videoIszButtonsFlow.value = p.getBoolean("video_isz_buttons", false)
    }

    fun setWhileRecording(on: Boolean) {
        whileRecordingFlow.value = on
        prefs?.edit()?.putBoolean("pinch_recording", on)?.apply()
    }

    fun setVideoIsz(on: Boolean) {
        videoIszFlow.value = on
        prefs?.edit()?.putBoolean("video_isz", on)?.apply()
    }

    fun setVideoIszButtons(on: Boolean) {
        videoIszButtonsFlow.value = on
        prefs?.edit()?.putBoolean("video_isz_buttons", on)?.apply()
    }

    fun setEnabled(on: Boolean) {
        enabledFlow.value = on
        prefs?.edit()?.putBoolean("pinch", on)?.apply()
        if (!on) zoomsFlow.value = emptyMap()
    }

    fun zoomOf(lensId: String): Float = zoomsFlow.value[lensId] ?: 1f

    fun set(lensId: String, zoom: Float) {
        val z = zoom.coerceIn(1f, MAX)
        zoomsFlow.value = if (z <= 1.001f) zoomsFlow.value - lensId else zoomsFlow.value + (lensId to z)
    }
}
