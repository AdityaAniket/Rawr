package com.rawr.camera.night

import com.rawr.camera.fixtures.CaptureFixtures
import com.rawr.camera.model.CaptureMode
import com.rawr.camera.model.CaptureUiState
import com.rawr.camera.model.LensCapability
import org.junit.Test
import kotlin.test.assertEquals

/** The controller's part as in NativeCaptureScreenController: each mode's last lens written on a pick, and read on a change of mode. */
class NightLensTest {
    private val lenses = listOf("0.6x Normal", "1x Normal", "1x DCG", "Tele DCG").map { LensCapability(it, it) }
    private var state = CaptureUiState(CaptureFixtures.baseline().copy(lenses = lenses)).copy(selectedLensId = "1x Normal", captureMode = CaptureMode.Photo)
    private var sky = false
    private var held = false
    private val memory = mutableMapOf<CaptureMode, String>()
    private val night = NightLens({ state }, { sky }, { memory[CaptureMode.Photo] }, { memory[CaptureMode.Photo] = it }, ::pick, { held }, { held = it })

    private fun remember(mode: CaptureMode, id: String) { if (mode != CaptureMode.Photo || !night.held) memory[mode] = id }
    private fun pick(id: String) { state = state.copy(selectedLensId = id); remember(state.captureMode, id) }
    private fun go(mode: CaptureMode, nightOn: Boolean = false) {
        sky = nightOn
        if (state.captureMode != mode) {
            remember(state.captureMode, state.selectedLensId)
            state = state.copy(captureMode = mode)
            memory[mode]?.let { if (it != state.selectedLensId) pick(it) }
        }
        night.settle()
    }

    @Test fun photoGetsItsLensBack() {
        night.settle()
        pick("Tele DCG")
        go(CaptureMode.Photo, nightOn = true)
        pick("1x DCG")  // ASTRO
        pick("0.6x Normal")  // then another by hand
        night.settle()
        go(CaptureMode.Photo)
        assertEquals("Tele DCG", state.selectedLensId)
        pick("1x Normal")
        go(CaptureMode.Photo, nightOn = true)
        go(CaptureMode.Photo)
        assertEquals("1x Normal", state.selectedLensId)
    }

    @Test fun astroMovingBeforeTheChangeIsSeen() {
        pick("Tele DCG")
        sky = true
        pick("1x DCG")
        night.settle()
        go(CaptureMode.Photo)
        assertEquals("Tele DCG", state.selectedLensId)
    }

    @Test fun videoOpensOnItsOwnAndPhotoStillComesBack() {
        go(CaptureMode.Video); pick("0.6x Normal")
        go(CaptureMode.Photo); pick("Tele DCG")
        go(CaptureMode.Photo, nightOn = true); pick("1x DCG")
        go(CaptureMode.Video)
        assertEquals("0.6x Normal", state.selectedLensId)
        go(CaptureMode.Photo)
        assertEquals("Tele DCG", state.selectedLensId)
        // From Video straight to NIGHT: Photo's lens stays Photo's.
        go(CaptureMode.Video)
        go(CaptureMode.Photo, nightOn = true); pick("1x DCG")
        go(CaptureMode.Photo)
        assertEquals("Tele DCG", state.selectedLensId)
    }

    @Test fun closedInNightItOpensOnPhotosLens() {
        pick("Tele DCG")
        go(CaptureMode.Photo, nightOn = true); pick("1x DCG")
        sky = false  // a new launch: NIGHT is off, the last lens used opens first
        val open = state
        state = open.copy(selectedLensId = "")
        night.settle()  // no lens yet
        state = open
        night.settle()
        assertEquals("Tele DCG", state.selectedLensId)
        assertEquals(false, held)
    }

    @Test fun aLensHiddenSinceIsLeftAlone() {
        pick("Tele DCG")
        go(CaptureMode.Photo, nightOn = true); pick("1x DCG")
        state = state.copy(capabilities = state.capabilities.copy(lenses = lenses.dropLast(1)))
        go(CaptureMode.Photo)
        assertEquals("1x DCG", state.selectedLensId)
        assertEquals(false, held)
    }
}
