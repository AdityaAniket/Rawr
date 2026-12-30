package com.rawr.camera.model

import com.rawr.camera.fixtures.CaptureFixtures
import kotlin.test.*

class CaptureTelemetryTest {
    @Test fun monitorAndFaceUpdatesLeaveTheControlProjectionUnchanged() {
        val state = CaptureUiState(CaptureFixtures.baseline())
        val observed = state.copy(rawFps = 29.8, viewfinderFps = 30.0, sensitivityBoost = 150,
            faceDetections = listOf(FaceDetection(.1f, .2f, .3f, .4f, 90)))
        assertEquals(state.controlProjection(), observed.controlProjection())
        assertNotEquals(state.monitorProjection(), observed.monitorProjection())
    }

    @Test fun appliedExposureSeedsRemainAvailableToAutomaticControlGestures() {
        val applied = ExposureAppliedState(AppliedExposureReadout("1/60"), AppliedExposureReadout("800"), null)
        val state = CaptureUiState(CaptureFixtures.baseline(), exposureApplied = applied)
        assertEquals(applied, state.controlProjection().exposureApplied)
        assertEquals(applied, state.monitorProjection().exposureApplied)
    }

    @Test fun theLineShowsTheEvOfItsButtonNotTheCamerasZero() {
        val base = CaptureUiState(CaptureFixtures.baseline(),
            exposureApplied = ExposureAppliedState(null, null, AppliedExposureReadout("+0.0")))
        base.capabilities.ev.candidates.forEach { ev ->
            val state = base.copy(exposureControl = base.exposureControl.copy(mode = ExposureMode.Auto, requestedEvId = ev.id))
            assertEquals(ev.displayLabel, state.monitorProjection().evOrMeterLabel)
        }
        val manual = base.copy(exposureControl = base.exposureControl.copy(mode = ExposureMode.Manual))
        assertEquals("+0.0", manual.monitorProjection().evOrMeterLabel)
        assertEquals("—", manual.copy(exposureApplied = ExposureAppliedState(null, null, null)).monitorProjection().evOrMeterLabel)
    }
}
