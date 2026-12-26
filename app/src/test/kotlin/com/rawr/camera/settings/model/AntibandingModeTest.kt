package com.rawr.camera.settings.model

import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertNull

class AntibandingModeTest {
    @Test
    fun mainsFrequencyFollowsTheRegion() {
        assertEquals(50, mainsHzForRegion("ID"))
        assertEquals(50, mainsHzForRegion("de"))
        assertEquals(60, mainsHzForRegion("US"))
        assertEquals(60, mainsHzForRegion("KR"))
        assertNull(mainsHzForRegion("JP"))
        assertNull(mainsHzForRegion(""))
    }

    @Test
    fun autoWithRawrAeUsesTheRegionsMains() {
        assertEquals(1, antibandingModeFor(AntiFlicker.Auto, rawrAeOn = true, region = "ID"))
        assertEquals(2, antibandingModeFor(AntiFlicker.Auto, rawrAeOn = true, region = "US"))
        // Both frequencies in use, or unknown: the camera's own detection stays in charge.
        assertEquals(3, antibandingModeFor(AntiFlicker.Auto, rawrAeOn = true, region = "JP"))
    }

    @Test
    fun chosenModesAndTheCamerasAeAreNeverOverridden() {
        assertEquals(3, antibandingModeFor(AntiFlicker.Auto, rawrAeOn = false, region = "ID"))
        assertEquals(2, antibandingModeFor(AntiFlicker.Hz60, rawrAeOn = true, region = "ID"))
        assertEquals(0, antibandingModeFor(AntiFlicker.Off, rawrAeOn = true, region = "ID"))
    }
}
