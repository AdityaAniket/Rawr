package com.rawr.camera.ui

import com.rawr.camera.architecture.CaptureAction
import com.rawr.camera.architecture.SelectLens
import com.rawr.camera.architecture.SetCaptureMode
import com.rawr.camera.architecture.SetFocusMode
import com.rawr.camera.architecture.SetManualFocus
import com.rawr.camera.architecture.SetVideoFps
import com.rawr.camera.architecture.SetVideoResolution
import com.rawr.camera.architecture.ToggleFilmSim
import com.rawr.camera.architecture.TriggerCapture
import com.rawr.camera.fixtures.CaptureFixtures
import com.rawr.camera.model.CaptureMode
import com.rawr.camera.model.CaptureUiState
import com.rawr.camera.model.FocusMode
import com.rawr.camera.model.LensCapability
import com.rawr.camera.model.ManualFocusCapability
import com.rawr.camera.model.PendingCapture
import com.rawr.camera.model.VideoZoomButtons
import com.rawr.camera.settings.model.DigitalZoomSettings
import com.rawr.camera.video.VideoResolutionMode
import kotlinx.coroutines.runBlocking
import org.junit.After
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import kotlin.test.assertEquals
import kotlin.test.assertTrue

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34])
class IszVideoTestTest {
    private var state = CaptureUiState(CaptureFixtures.baseline().copy(lenses = listOf("0.6x Normal", "1x Normal", "1x DCG", "1x ISZ", "Tele Normal")
        .map { LensCapability(it, it) })).copy(selectedLensId = "Tele Normal", captureMode = CaptureMode.Photo, filmSimEnabled = true,
        videoResolution = VideoResolutionMode.OPEN_GATE, videoFps = 24)
    private var recording = false
    private var zoom = 1.0
    private var highest = 1.0
    private val seen = mutableListOf<String>()
    private val photos = mutableListOf<String>()
    private var saves = true
    private var held: Pair<Float, String>? = null
    private var ready: ManualFocusCapability? = null
    private var switchedAt = 0L

    private fun dispatch(a: CaptureAction) {
        state = when (a) {
            is SelectLens -> {
                if (recording) seen += a.id
                // As on the phone: the new lens has no manual focus until its first frames are in.
                state.capabilities.manualFocus.takeIf { it.supported }?.let { ready = it }
                switchedAt = System.nanoTime()
                state.copy(selectedLensId = a.id, capabilities = state.capabilities.copy(manualFocus = ManualFocusCapability(false)))
            }
            is SetCaptureMode -> state.copy(captureMode = a.mode)
            is SetFocusMode -> state.copy(focus = state.focus.copy(mode = a.mode))
            is SetManualFocus -> { held = a.normalized to state.selectedLensId; state.copy(focus = state.focus.copy(mode = FocusMode.Mf, mfNormalized = a.normalized)) }
            is SetVideoFps -> state.copy(videoFps = a.fps)
            is SetVideoResolution -> state.copy(videoResolution = a.value)
            ToggleFilmSim -> state.copy(filmSimEnabled = !state.filmSimEnabled)
            TriggerCapture -> { photos += state.selectedLensId; state.copy(pendingCaptures = listOf(PendingCapture(photos.size.toLong(), true, terminal = saves))) }
            else -> state
        }
    }

    private fun arrived() {
        if (System.nanoTime() - switchedAt < 400_000_000L) return
        ready?.let { state = state.copy(capabilities = state.capabilities.copy(manualFocus = it)) }
    }

    private fun test(starts: Boolean = true) = IszVideoTest({ arrived(); state }, ::dispatch, { recording }, {
        assertEquals(listOf(CaptureMode.Video, false, VideoResolutionMode.UHD4K, 30, "1x Normal"),
            listOf(state.captureMode, state.filmSimEnabled, state.videoResolution, state.videoFps, state.selectedLensId))
        recording = starts
    }, { recording = false }, { "" }, { _, _ -> })

    @After fun tidy() {
        ZoomDialBridge.zoomBy = null; ZoomDialBridge.span = null
        ZoomDialState.open = false; ZoomDialState.dragging = false
    }

    private fun assertAsBefore() = assertEquals(listOf(CaptureMode.Photo, true, VideoResolutionMode.OPEN_GATE, 24),
        listOf(state.captureMode, state.filmSimEnabled, state.videoResolution, state.videoFps))

    @Test fun itRecordsTheWholeRoundAndPutsEverythingBack() = runBlocking {
        ZoomDialBridge.zoomBy = { zoom *= it; highest = maxOf(highest, zoom) }
        ZoomDialBridge.span = { ZoomSpan(zoom, .6, 120.0, emptyList()) }
        val t = test()
        t.run()
        assertEquals("done", t.status)
        assertEquals(listOf("1x ISZ", "1x Normal"), seen)
        assertTrue(highest in 3.95..4.05 && zoom in .98..1.02, "$highest $zoom")
        assertEquals(false, recording || ZoomDialState.dragging)
        assertAsBefore()
    }

    @Test fun fivePhotosAndNoVideo() = runBlocking {
        state = state.copy(capabilities = state.capabilities.copy(lenses = state.capabilities.lenses + LensCapability("Tele ISZ", "Tele ISZ"),
            manualFocus = state.capabilities.manualFocus.copy(supported = true, minimumFocusDistance = 10f)),
            focus = state.focus.copy(appliedFocusDiopters = 0.5f))
        val t = IszVideoTest({ arrived(); state }, ::dispatch, { recording }, { error("no video in the photo round") }, {}, { "" }, { _, _ -> })
        t.runPhotos()
        assertEquals("done", t.status)
        assertEquals(listOf("1x ISZ", "Tele ISZ", "Tele ISZ", "1x ISZ", "1x ISZ"), photos)
        assertEquals(FocusMode.Af, state.focus.mode)
        assertAsBefore()
    }

    @Test fun theVideoFocusRoundRecordsWithoutAndWithIsz() = runBlocking {
        com.rawr.camera.model.FixedIsz.on = true
        state = state.copy(capabilities = state.capabilities.copy(lenses = state.capabilities.lenses + LensCapability("Tele ISZ", "Tele ISZ")))
        val starts = mutableListOf<String>()
        // As the controller: a pick goes through the video's buttons first.
        val send = { a: CaptureAction ->
            if (a is SelectLens) {
                val pick = VideoZoomButtons.pick(a.id, state, recording)
                pick.zoom?.let { (lens, zoom) -> DigitalZoomSettings.set(lens, zoom) }
                pick.lens?.let { dispatch(SelectLens(it)) } ?: Unit
            } else dispatch(a)
        }
        try {
            val t = IszVideoTest({ state }, send, { recording }, {
                starts += "${state.selectedLensId} ${VideoZoomButtons.shown(state)}"; recording = true
            }, { recording = false }, { "" }, { _, _ -> })
            t.runFocus()
            assertEquals("done", t.status)
        } finally { com.rawr.camera.model.FixedIsz.on = false }
        assertEquals(listOf("1x Normal 1x ISZ", "1x ISZ null"), starts)
        assertEquals(listOf("Tele ISZ", "1x ISZ", "1x Normal"), seen)
        assertEquals(false, DigitalZoomSettings.videoIszButtons.value)
        assertEquals(emptyList(), photos)
        assertAsBefore()
    }

    @Test fun itSaysWhyItStopped() = runBlocking {
        val t = test(starts = false)
        t.run()
        assertEquals("failed the recording did not start", t.status)
        assertAsBefore()
    }
}
