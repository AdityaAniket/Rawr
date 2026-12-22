package com.rawr.camera.model

import com.rawr.camera.settings.model.LocalToneLevel
import com.rawr.camera.settings.model.LookSettings
import com.rawr.camera.settings.model.LookTonemap
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class LookStripStateTest {
    @Test
    fun everyStripItemHasAControl() {
        for (t in LookStripTonemaps) for (on in listOf(false, true)) {
            val look = LookSettings(tonemap = t, localToneOn = on, dehazeOn = on)
            val state = lookStripState(look, 0, t.label)
            for (item in state.sections.flatMap { it.items }) when (item) {
                is FilmStripItem.Numeric -> assertTrue("${t.name} ${item.key}", item.key in state.params)
                is FilmStripItem.Discrete -> assertTrue("${t.name} ${item.key}", item.key in state.discretes)
                is FilmStripItem.Flag -> assertTrue(item.key in state.flags)
            }
        }
    }

    @Test
    fun theStripIsExposureLocalToneAndDehazeWhateverTheTonemap() {
        for (t in LookTonemap.entries) {
            assertEquals(listOf("light", "local", "dehaze"), lookStripState(LookSettings(tonemap = t), 0, "").sections.map { it.key })
        }
    }

    @Test
    fun renderExposureIsLabelledApartFromCaptureExposure() {
        assertEquals("RENDER EV", lookStripState(LookSettings(), 0, "").params.getValue(LOOK_STRIP_EXPOSURE_KEY).shortLabel)
    }

    @Test
    fun slidersShowOnlyWhileTheirToolRuns() {
        fun keys(look: LookSettings) = lookStripState(look, 0, "").params.keys
        val off = LookSettings(localToneOn = false, dehazeOn = false)
        assertEquals(setOf(LOOK_STRIP_EXPOSURE_KEY), keys(off))
        assertEquals(setOf(LOOK_STRIP_EXPOSURE_KEY, "localToneRange", "localToneShadows", "localToneHighlights", "localToneDetail"),
            keys(off.copy(localToneOn = true)))
        assertEquals(setOf(LOOK_STRIP_EXPOSURE_KEY, "dehaze", "dehazeDistance"), keys(off.copy(dehazeOn = true)))
    }

    @Test
    fun scrubAndResetRoundTrip() {
        val look = LookSettings(tonemap = LookTonemap.Sigmoid, localToneOn = true, dehazeOn = true)
        val edited = applyLookStrip(applyLookStrip(look, "localToneShadows", 12f), "dehaze", 30f)
        assertEquals(12f, edited.localToneShadows, 0f)
        assertEquals(0.3f, edited.dehaze, 1e-6f)
        assertEquals(12f, lookStripState(edited, 0, "").params.getValue("localToneShadows").value, 0f)
        assertFalse(lookStripState(edited, 0, "").params.getValue("localToneShadows").isDefault)
        assertEquals(look, applyLookStrip(applyLookStrip(edited, "localToneShadows", null), "dehaze", null))
    }

    @Test
    fun localToneSwitchHidesAndKeepsTheSliders() {
        val on = lookStripState(LookSettings(), 0, "")
        assertTrue(on.flags.getValue("localToneOn").enabled)
        assertTrue("localToneShadows" in on.params)
        val off = applyLookStripFlag(applyLookStrip(LookSettings(), "localToneShadows", 12f), "localToneOn", false)
        assertFalse(off.localToneOn)
        assertEquals(12f, off.localToneShadows, 0f)
        assertFalse("localToneShadows" in lookStripState(off, 0, "").params)
        assertTrue(lookStripState(off, 0, "").modified)
    }

    @Test
    fun resetGoesBackToTheSavedLook() {
        val saved = LookSettings(localToneShadows = 20f)
        val edited = applyLookStrip(saved, "localToneShadows", 35f, saved)
        val state = lookStripState(edited, 0, "", saved)
        assertEquals(20f, state.params.getValue("localToneShadows").defaultValue, 0f)
        assertFalse(state.params.getValue("localToneShadows").isDefault)
        assertEquals(saved, applyLookStrip(edited, "localToneShadows", null, saved))
        // At the saved value nothing is highlighted, though it is not zero.
        assertTrue(lookStripState(saved, 0, "", saved).params.getValue("localToneShadows").isDefault)
        assertFalse(lookStripState(saved, 0, "", saved).modified)
    }

    @Test
    fun rangeAndDistanceAreInTheStripWhileTheirToolRuns() {
        val state = lookStripState(LookSettings(dehazeOn = true), 0, "")
        assertTrue("localToneRange" in state.params)
        assertTrue("dehazeDistance" in state.params)
        assertFalse("localToneRange" in lookStripState(LookSettings(localToneAuto = false), 0, "").params)
        assertFalse("dehazeDistance" in lookStripState(LookSettings(), 0, "").params)
        val moved = applyLookStrip(applyLookStrip(LookSettings(dehazeOn = true), "dehazeDistance", 0.6f), "localToneRange", 5f)
        assertEquals(0.6f, moved.dehazeDistance, 1e-6f)
        assertEquals(5f, moved.localToneTarget, 1e-6f)
    }
}
