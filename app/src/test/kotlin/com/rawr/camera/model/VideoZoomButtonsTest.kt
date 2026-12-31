package com.rawr.camera.model

import com.rawr.camera.fixtures.CaptureFixtures
import com.rawr.camera.integration.LeitzRing
import com.rawr.camera.model.VideoZoomButtons.Pick
import com.rawr.camera.settings.model.DigitalZoomSettings
import org.junit.After
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertNull

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34])
class VideoZoomButtonsTest {
    private val state = CaptureUiState(CaptureFixtures.baseline().copy(
        lenses = listOf("1x Normal", "1x ISZ", "Tele Normal", "Tele ISZ", FixedIsz.MOVING, "Front").map { LensCapability(it, it) }))
        .copy(selectedLensId = "1x Normal", captureMode = CaptureMode.Video, teleZoomMm = 75)

    // The Leitzphone's ring zooms by default: a recording then follows the zoom.
    private fun ring(use: LeitzRing.Use) = LeitzRing.setUse(org.robolectric.RuntimeEnvironment.getApplication(), use)
    @Before fun on() { FixedIsz.on = true; DigitalZoomSettings.setVideoIszButtons(false); ring(LeitzRing.Use.Off) }
    @After fun off() {
        FixedIsz.on = false
        ring(LeitzRing.Use.Zoom)
        DigitalZoomSettings.setVideoIszButtons(false)
        DigitalZoomSettings.setWhileRecording(false)
        DigitalZoomSettings.zooms.value.keys.forEach { DigitalZoomSettings.set(it, 1f) }
    }

    @Test fun theTwoButtonsAreTheirLensAtTwoTimes() {
        assertEquals(Pick(null, "1x Normal" to 2f), VideoZoomButtons.pick("1x ISZ", state, false))  // already on the 1x
        assertEquals(Pick("Tele Normal", "Tele Normal" to 2f, 100), VideoZoomButtons.pick("Tele ISZ", state, false))
        assertEquals(Pick("Tele Normal", "Tele Normal" to 2f), VideoZoomButtons.pick(FixedIsz.MOVING, state, false))
        assertEquals(Pick("Front"), VideoZoomButtons.pick("Front", state, false))
        assertEquals("2x Digital", VideoZoomButtons.label("1x ISZ", true))
        assertEquals("8.6x Digital", VideoZoomButtons.label("Tele ISZ", true))
    }

    /** Video opened from cold on the lens it was left on (CaptureViewModel.openIn): the zoom itself does not come back. */
    @Test fun theLensUnderEachButton() {
        assertEquals("1x Normal", VideoZoomButtons.lensUnder("1x ISZ"))
        assertEquals("Tele Normal", VideoZoomButtons.lensUnder("Tele ISZ"))
        assertEquals("Tele Normal", VideoZoomButtons.lensUnder(FixedIsz.MOVING))
        assertEquals("Front", VideoZoomButtons.lensUnder("Front"))
        assertNull(VideoZoomButtons.lensUnder(null))
    }

    @Test fun theButtonIsLitAtItsZoomAndTheLensOwnGoesBack() {
        assertNull(VideoZoomButtons.shown(state))
        DigitalZoomSettings.set("1x Normal", 2f)
        assertEquals("1x ISZ", VideoZoomButtons.shown(state))
        assertEquals(Pick(null, "1x Normal" to 1f), VideoZoomButtons.pick("1x Normal", state, false))
        DigitalZoomSettings.set("Tele Normal", 2f)
        val tele = state.copy(selectedLensId = "Tele Normal")
        assertNull(VideoZoomButtons.shown(tele))  // 6.4x
        assertEquals("Tele ISZ", VideoZoomButtons.shown(tele.copy(teleZoomMm = 100)))
    }

    @Test fun aRecordingWithAFixedZoomKeepsIt() {
        assertEquals(Pick(null, refused = true), VideoZoomButtons.pick("1x ISZ", state, true))
        assertEquals(Pick("Tele Normal"), VideoZoomButtons.pick("Tele Normal", state, true))
        DigitalZoomSettings.set("1x Normal", 2f)
        assertEquals(Pick(null), VideoZoomButtons.pick("1x ISZ", state, true))  // there already
        assertEquals(Pick(null, refused = true), VideoZoomButtons.pick("Tele Normal", state, true))
        DigitalZoomSettings.setWhileRecording(true)
        assertEquals(Pick("Tele Normal", "Tele Normal" to 2f, 100), VideoZoomButtons.pick("Tele ISZ", state, true))
    }

    @Test fun elsewhereTheyAreTheInSensorZoom() {
        assertEquals(Pick("1x ISZ"), VideoZoomButtons.pick("1x ISZ", state.copy(captureMode = CaptureMode.Photo), false))
        DigitalZoomSettings.setVideoIszButtons(true)
        assertFalse(VideoZoomButtons.digital(state))
        assertEquals(Pick("Tele ISZ"), VideoZoomButtons.pick("Tele ISZ", state, true))
        assertEquals("1x ISZ", VideoZoomButtons.label("1x ISZ", false))
    }
}
