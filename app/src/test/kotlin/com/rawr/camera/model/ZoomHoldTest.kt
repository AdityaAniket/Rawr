package com.rawr.camera.model

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class ZoomHoldTest {
    @Test
    fun aLensKeepsAZoomThatStillReadsAsItsOwn() {
        assertTrue(ZoomHold.holds(1.0, 0.9998))
        assertTrue(ZoomHold.holds(1.0, 0.96))
        assertFalse(ZoomHold.holds(1.0, 0.95))
        assertFalse(ZoomHold.holds(1.0, 1.0))
    }

    @Test
    fun letGoJustUnderALensItGoesToIt() {
        val bases = listOf(0.6, 1.0, 2.0, 3.205)
        assertEquals(1.0, ZoomHold.settle(0.9998, bases)!!, 1e-9)
        assertEquals(3.205, ZoomHold.settle(3.1, bases)!!, 1e-9)
        assertNull(ZoomHold.settle(0.9, bases))
        assertNull(ZoomHold.settle(1.0, bases))
        assertNull(ZoomHold.settle(1.02, bases))
    }

    @Test
    fun theLightIsBelievedOnceTheLensHasSettled() {
        assertTrue(AutoIsz.settled(40.0, 0.0, 200L))  // daylight
        assertFalse(AutoIsz.settled(27_000.0, 0.0, 300L))
        assertFalse(AutoIsz.settled(27_000.0, 20_000.0, 2_000L))
        assertTrue(AutoIsz.settled(27_000.0, 26_000.0, 2_000L))
        assertTrue(AutoIsz.settled(27_000.0, 0.0, 5_000L))
    }
}
