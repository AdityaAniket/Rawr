package com.rawr.camera.model

import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test

class FixedIszTest {
    private val lenses = listOf("1x Normal" to "main", "1x ISZ" to "main", "Tele Normal" to "tele:z4.30", "Tele ISZ" to "tele:z4.30")
        .map { (id, group) -> LensCapability(id, id, "0", "", group) }

    @Before fun on() { FixedIsz.on = true }
    @After fun off() { FixedIsz.on = false }

    @Test
    fun namedByTheirZoomWithAButtonEach() {
        val shown = lenses.map(FixedIsz::of)
        assertEquals(listOf("1x Normal", "2x ISZ", "Tele Normal", "8.6x ISZ"), shown.map { it.displayName })
        assertEquals(listOf("main", "lens:1x ISZ", "tele:z4.30", "lens:Tele ISZ"), shown.map { it.barGroup })
        assertEquals(shown, shown.map(FixedIsz::of))
    }

    @Test
    fun theTelesOpticsStayAt100() {
        val (tele, isz) = lenses.map(FixedIsz::of).takeLast(2)
        assertTrue(TeleOpticalZoom.supports(tele))
        assertFalse(TeleOpticalZoom.supports(isz))
        assertEquals("8.6x ISZ", TeleOpticalZoom.displayName(isz, 75))
        assertEquals(8.55, TeleOpticalZoom.zoomBase(isz, 75)!!, .01)
        assertEquals(2.0, TeleOpticalZoom.zoomBase(FixedIsz.of(lenses[1]), 75)!!, 1e-9)
        assertEquals("Tele ISZ", TeleOpticalZoom.legacyFixedLens("4.3x ISZ", lenses))
    }

    @Test
    fun otherPhonesKeepTheirs() {
        FixedIsz.on = false
        assertEquals(lenses, lenses.map(FixedIsz::of))
        assertNull(FixedIsz.zoom("1x ISZ"))
    }
}
