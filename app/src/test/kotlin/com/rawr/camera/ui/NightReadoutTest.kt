package com.rawr.camera.ui

import com.rawr.camera.model.LongExposureUiState
import com.rawr.camera.night.NightPlan
import com.rawr.camera.night.NightRun
import com.rawr.camera.night.NightShot
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertNull

/** Rawr 17U fork: what a NIGHT / LONG run shows at the shutter. */
class NightReadoutTest {
    private val astro = NightRun.Run(NightShot(NightPlan.Astro, 15.0, 125, 4), 10_000L)
    private val none = LongExposureUiState()

    @Test fun planTimeUntilTheCameraSaysItsOwn() {
        val r = nightReadout(astro, null, none, 40_000L)
        assertEquals("3/4", r.count)
        assertEquals("30 s", r.time)
        assertEquals("ISO 125", r.iso)
        assertEquals(.5f, r.progress, .001f)
    }

    @Test fun theCamerasTimeWins() {
        val camera = LongExposureUiState(activeNs = 60_000_000_000L, startMs = 10_000L, totalMs = 74_000L)
        val r = nightReadout(astro, null, camera, 47_000L)
        assertEquals("37 s", r.time)
        assertEquals(.5f, r.progress, .001f)
        // Past the plan's 60 s the camera is still at it: the count goes on.
        assertEquals("9 s", nightReadout(astro, null, camera, 75_000L).time)
        // An exposure from before this press is not this run's.
        assertEquals("30 s", nightReadout(astro, null, camera.copy(startMs = 1_000L), 40_000L).time)
    }

    @Test fun mergingShowsAFullRingAndNoTime() {
        val r = nightReadout(astro.copy(acquired = true), null, none, 90_000L)
        assertEquals("MERGING", r.count)
        assertNull(r.time)
        assertEquals(1f, r.progress)
    }

    @Test fun starTrailsCountItsRealLength() {
        val run = NightRun.Run(NightShot(NightPlan.StarTrails, 10.0, 64, 60), 0L)
        val r = nightReadout(run, NightRun.Trails(21, 0L), none, 273_000L)
        assertEquals("21/60", r.count)
        assertEquals("7:15", r.time)
        assertEquals("SAVING", nightReadout(run, NightRun.Trails(60, 0L, finishing = true), none, 708_000L).count)
    }

    @Test fun endlessTrailsCountUpAndTheRingIsTheFrame() {
        val run = NightRun.Run(NightShot(NightPlan.StarTrails, 10.0, 64, 0), 0L)
        val r = nightReadout(run, NightRun.Trails(3, 0L), none, 41_300L)
        assertEquals("3", r.count)
        assertEquals("42 s", r.time)
        assertEquals(.5f, r.progress, .01f)
    }
}

/** Rawr 17U fork: a sheet over the picture clears with the keys, but keeps enough backing to read its choices. */
class SheetAlphaTest {
    @Test fun solidAsBeforeAndNeverUnderTheFloor() {
        assertEquals(.92f, sheetAlpha(.92f, 1f), .001f)
        assertEquals(.35f, sheetAlpha(.92f, 0f), .001f)
        assertEquals(.635f, sheetAlpha(.92f, .5f), .001f)
        assertEquals(.2f, sheetAlpha(.2f, 0f), .001f)
    }
}
