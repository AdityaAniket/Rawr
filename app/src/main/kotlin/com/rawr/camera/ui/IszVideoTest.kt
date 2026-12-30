package com.rawr.camera.ui

import android.util.Log
import com.rawr.camera.architecture.CaptureAction
import com.rawr.camera.architecture.FocusAt
import com.rawr.camera.architecture.SelectLens
import com.rawr.camera.architecture.SetCaptureMode
import com.rawr.camera.architecture.SetFocusMode
import com.rawr.camera.architecture.SetManualFocus
import com.rawr.camera.architecture.SetVideoFps
import com.rawr.camera.architecture.SetVideoResolution
import com.rawr.camera.architecture.ToggleFilmSim
import com.rawr.camera.architecture.TriggerCapture
import com.rawr.camera.model.AutoIsz
import com.rawr.camera.model.CaptureMode
import com.rawr.camera.model.CaptureUiState
import com.rawr.camera.model.FocusMode
import com.rawr.camera.model.NormalizedPoint
import com.rawr.camera.video.VideoResolutionMode
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlin.math.pow

/**
 * Rawr 17U fork, private test build only: the in-sensor zoom's video test, done by the app itself (UiTour's "isz", asked for by
 * termux/rawr-isz.sh), so Paulo only holds the phone. 4K30 without FILM: 1x, the 2x ISZ button, 1x again, then a slow zoom to
 * the tele and back, as the finger on the lens bar does it. "iszphoto" is the same for photos, five of them
 * and no video. "iszfocus": two recordings, the 2x as digital
 * zoom and the ISZ from one to the other; the log gets the focus. What was set before comes back at the end.
 */
internal class IszVideoTest(
    private val state: () -> CaptureUiState,
    private val dispatch: (CaptureAction) -> Unit,
    private val recording: () -> Boolean,
    private val start: suspend () -> Unit,
    private val stop: () -> Unit,
    /** What the camera says of its focus now: distance (diopters) and autofocus state. */
    private val focus: () -> String,
    /** A line on the screen, and with [buzz] a vibration: the script's own words are behind the app. */
    private val say: (text: String, buzz: Boolean) -> Unit
) {
    /** "idle", "running ...", "done" or "failed ...". */
    @Volatile var status = "idle"
        private set

    private class Failed(message: String) : Exception(message)

    private suspend fun until(what: String, ms: Long, met: () -> Boolean) {
        var left = ms
        while (!met()) {
            if (left <= 0) throw Failed(what)
            delay(50)
            left -= 50
        }
    }

    private fun mark(what: String) {
        status = "running $what"
        Log.i("RawrUiTour", "ISZ_TEST $what lens=${state().selectedLensId}")
    }

    private suspend fun lens(id: String) {
        // As a tap on the button: an in-sensor zoom picked on purpose stays, in the dark too.
        if (AutoIsz.entered == id) AutoIsz.entered = null
        mark("tap $id")
        dispatch(SelectLens(id))
        until("no $id", 5_000) { state().selectedLensId == id }
    }

    /** One finger's drag from the zoom now to [zoom], [ms] long. */
    private suspend fun drag(zoom: Double, ms: Int) {
        ZoomDialState.refresh()
        val steps = ms / STEP_MS
        val factor = (zoom / ZoomDialState.zoom).pow(1.0 / steps)
        repeat(steps) {
            ZoomDialBridge.zoomBy?.invoke(factor)
            ZoomDialState.refresh()
            ZoomDialState.touchedAt = android.os.SystemClock.uptimeMillis()
            delay(STEP_MS.toLong())
        }
    }

    /** A photo, waited for until it is saved. */
    private suspend fun shoot(what: String) {
        val before = state().pendingCaptures.map { it.id }.toSet()
        mark("photo $what")
        dispatch(TriggerCapture)
        until("no photo: $what", 6_000) { state().pendingCaptures.any { it.id !in before } }
        until("photo not saved: $what", 40_000) { state().pendingCaptures.none { it.id !in before && !it.terminal } }
    }

    /**
     * PHOTO only, no video (Paulo, Dec 29: with the phone left pointing, the 2x ISZ kept jumping): the 2x ISZ, which holds the focus
     * it finds, the tele's ISZ, which does the same, then the 2x ISZ turned by hand to something near.
     */
    suspend fun runPhotos() = guarded { before, isz, one -> watched {
        if (before.captureMode != CaptureMode.Photo) dispatch(SetCaptureMode(CaptureMode.Photo))
        if (before.filmSimEnabled) dispatch(ToggleFilmSim)
        if (before.focus.mode != FocusMode.Af) dispatch(SetFocusMode(FocusMode.Af))
        say("PHOTO mode. It starts in 5 s", false)
        delay(1_000)
        if (state().selectedLensId != one) lens(one)
        delay(4_000)
        say("5 photos, no video. Leave the phone pointing", true)
        lens(isz)
        delay(6_000)
        shoot("1 of 5: 2x")
        if (state().capabilities.lenses.any { it.id == "Tele ISZ" }) {
            lens("Tele ISZ")
            delay(12_000)
            shoot("2 of 5: tele ISZ")
            delay(3_000)
            shoot("3 of 5: tele ISZ")
        }
        // The hand's part: turned to something else, the 2x must focus again.
        lens(isz)
        delay(4_000)
        say("Now turn the phone: something NEAR in the CENTRE, and hold", true)
        mark("turn")
        delay(12_000)
        shoot("4 of 5: 2x turned")
        mark("tap in the centre")
        dispatch(FocusAt(NormalizedPoint(.5f, .5f)))
        delay(5_000)
        shoot("5 of 5: 2x tapped")
    } }

    /** The log gets every change of the focus while [round] runs. */
    private suspend fun watched(round: suspend () -> Unit) = coroutineScope {
        val watch = launch {
            var last = ""
            while (true) {
                val now = focus()
                if (now != last) Log.i("RawrUiTour", "ISZ_FOCUS lens=${state().selectedLensId} $now")
                last = now
                delay(60)
            }
        }
        try { round() } finally { watch.cancel() }
    }

    /**
     * Two recordings and a look at PHOTO. First the 2x as digital zoom (Settings > Video), short. Then with ISZ: the 2x in focus before
     * it, the 8.6x, where the camera focuses, the 2x again, where the last distance goes on, and the 1x. Then how fast the 8.6x is
     * ready in PHOTO.
     */
    suspend fun runFocus() = guarded { before, isz, one -> watched { focusRound(before, isz, one) } }

    private suspend fun focusRound(before: CaptureUiState, isz: String, one: String) {
        val zoom = com.rawr.camera.settings.model.DigitalZoomSettings
        val buttons = zoom.videoIszButtons.value
        try {
            if (before.focus.mode != FocusMode.Af) dispatch(SetFocusMode(FocusMode.Af))
            video(before)
            say("Put it in the CENTRE. It starts in 10 s", false)
            zoom.setVideoIszButtons(false)
            delay(1_500)
            if (state().selectedLensId != one) lens(one)
            delay(7_000)
            mark("digital 2x")
            dispatch(SelectLens(isz))
            until("no digital 2x", 5_000) { com.rawr.camera.model.VideoZoomButtons.shown(state()) == isz }
            delay(1_500)
            record()
            say("Recording 1 of 2. Hold still until it says Done", true)
            delay(5_000)
            endRecording()
            zoom.setVideoIszButtons(true)
            delay(2_500)
            lens(one)
            zoom.set(one, 1f)
            delay(1_500)
            lens(isz)
            mark("1 the 2x focused before")
            delay(6_000)
            record()
            delay(4_000)
            if (state().capabilities.lenses.any { it.id == "Tele ISZ" }) {
                lens("Tele ISZ")
                mark("2 the 8.6x")
                delay(8_000)
                lens(isz)
                mark("3 the 2x again")
                delay(7_000)
            }
            lens(one)
            delay(3_000)
            endRecording()
            delay(2_000)
            dispatch(SetCaptureMode(CaptureMode.Photo))
            delay(2_000)
            if (state().selectedLensId != one) lens(one)
            delay(2_500)
            if (state().capabilities.lenses.any { it.id == "Tele ISZ" }) {
                lens("Tele ISZ")
                mark("4 the 8.6x in photo")
                delay(5_000)
            }
        } finally { zoom.setVideoIszButtons(buttons) }
    }

    private fun video(before: CaptureUiState) {
        if (before.captureMode != CaptureMode.Video) dispatch(SetCaptureMode(CaptureMode.Video))
        if (before.filmSimEnabled) dispatch(ToggleFilmSim)
        dispatch(SetVideoResolution(VideoResolutionMode.UHD4K))
        dispatch(SetVideoFps(30))
    }

    private suspend fun record() {
        mark("start")
        started = true
        start()
        until("the recording did not start", 8_000) { recording() }
    }

    private suspend fun endRecording() {
        mark("stop")
        stop()
        until("the recording did not stop", 15_000) { !recording() }
    }

    suspend fun run() = guarded { before, isz, one ->
        video(before)
        say("Aim at the sky with something dark in it. Recording in 5 s", false)
        delay(1_000)
        if (state().selectedLensId != one) lens(one)
        delay(4_000)
        record()
        say("Recording. Hold still, 25 s", true)
        delay(3_000)
        lens(isz)
        delay(4_000)
        lens(one)
        delay(3_000)
        mark("drag up")
        ZoomDialState.refresh()
        ZoomDialState.open = true
        ZoomDialState.dragging = true
        drag(4.0, 5_000)
        delay(800)
        mark("drag down")
        drag(1.0, 5_000)
        lift()
        delay(1_500)
        endRecording()
    }

    private var started = false

    private suspend fun guarded(round: suspend (before: CaptureUiState, isz: String, one: String) -> Unit) {
        if (status.startsWith("running")) return
        status = "running"
        val before = state()
        started = false
        try {
            if (recording()) throw Failed("already recording")
            com.rawr.camera.night.NightSettings.setMode(false)
            val lenses = before.capabilities.lenses
            val isz = lenses.firstOrNull { it.id == "1x ISZ" }?.id ?: throw Failed("this phone has no 1x ISZ")
            val one = com.rawr.camera.model.LensFilter.plain(lenses.filter { it.id.startsWith("1x ") })?.id ?: throw Failed("no 1x Normal")
            round(before, isz, one)
            restore(before)
            say("Done. Back to Termux", true)
            status = "done"
        } catch (e: Failed) {
            lift()
            if (started && recording()) stop()
            restore(before)
            say("Test stopped: ${e.message}", true)
            status = "failed ${e.message}"
        }
        Log.i("RawrUiTour", "ISZ_TEST $status")
    }

    private fun lift() {
        if (!ZoomDialState.dragging) return
        ZoomDialBridge.settle?.invoke()
        ZoomDialState.refresh()
        ZoomDialState.dragging = false
        ZoomDialState.touchedAt = android.os.SystemClock.uptimeMillis()
    }

    private fun restore(before: CaptureUiState) {
        if (state().focus.mode != before.focus.mode) {
            if (before.focus.mode == FocusMode.Mf) dispatch(SetManualFocus(before.focus.mfNormalized)) else dispatch(SetFocusMode(before.focus.mode))
        }
        dispatch(SetVideoResolution(before.videoResolution))
        dispatch(SetVideoFps(before.videoFps))
        if (state().filmSimEnabled != before.filmSimEnabled) dispatch(ToggleFilmSim)
        if (state().captureMode != before.captureMode) dispatch(SetCaptureMode(before.captureMode))
    }

    private companion object { const val STEP_MS = 40 }
}
