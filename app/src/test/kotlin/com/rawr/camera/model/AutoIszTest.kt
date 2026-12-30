package com.rawr.camera.model

import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test

class AutoIszTest {
    @Before fun on() { FixedIsz.on = true; AutoIsz.entered = null }
    @After fun off() { FixedIsz.on = false; AutoIsz.entered = null }

    private fun next(lens: String, zoom: Float, mm: Int = 75, allowed: Boolean = true, msIso: Double? = 500.0) =
        AutoIsz.next(AutoIsz.Now(lens, zoom, mm, allowed, msIso))

    @Test
    fun entersWhereTheFramingIsTheSame() {
        assertEquals("1x ISZ", next("1x Normal", 2f))
        assertNull(next("1x Normal", 1.9f))
        assertEquals("Tele ISZ", next("Tele Normal", 2f, mm = 100))
        assertNull(next("Tele Normal", 2f, mm = 75))
        assertNull(next("1x DCG", 3f))
    }

    @Test
    fun notInTheDarkAndNotBeforeTheFirstResult() {
        assertEquals("1x ISZ", next("1x Normal", 2f, msIso = 99_000.0))
        assertNull(next("1x Normal", 2f, msIso = 101_000.0))
        assertNull(next("1x Normal", 2f, msIso = null))
        assertNull(next("1x Normal", 2f, allowed = false))
    }

    @Test
    fun leavesOnlyWhatItEntered() {
        assertNull(next("1x ISZ", 1f, msIso = 900_000.0))  // by its button: it stays
        AutoIsz.entered = "1x ISZ"
        assertNull(next("1x ISZ", 1f, msIso = 250_000.0))
        assertEquals("1x Normal", next("1x ISZ", 1f, msIso = 310_000.0))
        assertEquals("1x Normal", next("1x ISZ", 1f, allowed = false))
    }

    @Test
    fun theMovingTeleIsNamedByItsOptics() {
        val moving = FixedIsz.of(LensCapability(FixedIsz.MOVING, FixedIsz.MOVING, "4", "", "tele:z4.30"))
        assertEquals("6.4x ISZ", TeleOpticalZoom.displayName(moving, 75))
        assertEquals("8.6x ISZ", TeleOpticalZoom.displayName(moving, 100))
        assertEquals("tele:z4.30", moving.barGroup)
        assertEquals(6.41, TeleOpticalZoom.zoomBase(moving, 75)!!, .01)
    }

    @Test
    fun aSlowWayDownIsNoRest() {
        val rest = ZoomRest()
        // Paulo's log, Dec 28, 13:26:29.5: from 2.20 to 1.95 in 0.96 s.
        for (i in 0..60) rest.update("1x Normal", 2.20f - 0.25f * i / 60, 16L * i)
        assertTrue(rest.falling)
        assertTrue(960L - rest.sinceMs < AutoIsz.REST_MS)
        // The finger stops there: a rest, still not from below.
        for (i in 1..20) rest.update("1x Normal", 1.95f + 0.004f * (i % 2), 960L + 16L * i)
        assertTrue(1280L - rest.sinceMs >= AutoIsz.REST_MS)
        assertTrue(rest.falling)
        // Out of the in-sensor zoom: the direction stays with the lens change.
        rest.update("1x ISZ", 1f, 1300L)
        assertTrue(rest.falling)
        assertEquals(1300L, rest.sinceMs)
    }

    @Test
    fun aTremblingFingerRests() {
        val rest = ZoomRest()
        rest.update("0.6 Normal", 1.4f, 0L)
        rest.update("0.6 Normal", 1.6f, 100L)
        for (i in 1..20) rest.update("0.6 Normal", 1.6f + 0.012f * (i % 3 - 1), 100L + 20L * i)
        assertFalse(rest.falling)
        assertEquals(100L, rest.sinceMs)
    }
}
