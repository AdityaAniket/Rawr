package com.rawr.camera.lofic

import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertNull
import kotlin.test.assertSame
import kotlin.test.assertTrue

class LoficExposureIntentTest {
    private fun intent(
        mode: Long,
        metered: Boolean = false,
        deferred: Long = 0L,
        normalShutterNs: Long = 0L,
        maxDropMilliEv: Long? = null,
        reportedPerRequestPpm: Long = 2_000_000L,
        isoMin: Long = 80L,
        isoMax: Long = 500L,
        autoShutterMaxNs: Long = 33_000_000L,
    ): LoficExposureIntent {
        val base = longArrayOf(
            mode, 90_000_000L, 640L, 50_000L, 100_000_000L, if (metered) 1L else 0L,
            deferred, 200L, autoShutterMaxNs, isoMin, isoMax, 10_000_000L, reportedPerRequestPpm, normalShutterNs
        )
        val raw = if (maxDropMilliEv != null) base + maxDropMilliEv else base
        return requireNotNull(LoficExposureIntent.decode(raw))
    }

    @Test fun manualAndViewfinderMeteringDoNotGetAnAutomaticOverride() {
        assertFalse(intent(1).shouldSolve(true))
        assertFalse(intent(0, metered = true).shouldSolve(true))
        assertFalse(intent(3).shouldSolve(false))
        assertTrue(intent(0).shouldSolve(true))
        assertTrue(intent(2, metered = true, deferred = 90_000_000L).shouldSolve(true))
        assertNull(LoficExposureIntent.decode(LongArray(9)))
        assertNull(LoficExposureIntent.decode(LongArray(13)))
        assertNull(LoficExposureIntent.decode(LongArray(14) { -1 }))
        assertNull(LoficExposureIntent.decode(LongArray(16)))
    }

    @Test fun autoAndIsoPriorityUseTheResolvedDcgCeiling() {
        for (mode in listOf(0L, 3L)) {
            val dim = intent(mode, normalShutterNs = 60_000_000L, autoShutterMaxNs = 66_666_667L)
            assertEquals(66_666_667L, dim.shutterLimit())
            assertEquals(20_000_000L, intent(mode, autoShutterMaxNs = 20_000_000L).shutterLimit())
            assertEquals(80_000_000L, intent(mode, autoShutterMaxNs = 80_000_000L).shutterLimit())
            assertEquals(100_000_000L, intent(mode, autoShutterMaxNs = 125_000_000L).shutterLimit())
        }
    }

    @Test fun captureRespectsShutterAndIsoCoordinates() {
        val defaults = requireNotNull(LoficExposureIntent.decode(longArrayOf(
            0, 0, 0, 50_000, 1_000_000_000, 0, 0, 0, 0, 50, 797, 0, 1_000_000, 0
        )))
        assertTrue(defaults.shouldSolve(true))
        assertEquals(66_666_667L, defaults.shutterLimit())
        assertEquals(LoficExposureIntent.DEFAULT_MAX_DROP_MILLI_EV, defaults.maxShutterDropMilliEv)
        val auto = intent(0)
        assertEquals(33_000_000L, auto.shutterLimit(125_000_000L))
        assertEquals(10_000_000L, auto.shutterLimit(10_000_000L))
        assertEquals(50_000L, auto.shutterLimit(1L))
        assertEquals(100_000_000L, intent(2).shutterLimit(1_000_000L))
        // At reportedPerRequest = 2.0, sensor analog max (797) is request ISO 399 and sensor base (50) is request ISO 25.
        assertEquals(399, intent(3).lockedIso)
        assertEquals(80, auto.isoMin)
        assertEquals(399, auto.isoMax)
        assertEquals(25, intent(0, isoMin = 10L, isoMax = 1000L, reportedPerRequestPpm = 2_000_000L).isoMin)
        assertEquals(399, intent(0, isoMin = 10L, isoMax = 1000L, reportedPerRequestPpm = 2_000_000L).isoMax)
        assertEquals(50, intent(0, isoMin = 10L, isoMax = 1000L, reportedPerRequestPpm = 1_000_000L).isoMin)
        assertEquals(797, intent(0, isoMin = 10L, isoMax = 1000L, reportedPerRequestPpm = 1_000_000L).isoMax)
        assertEquals(10_000_000L, auto.flickerNs)
        assertEquals(320, auto.requestIso(640))
    }

    @Test fun stillShutterReferencePrefersTheNormalMeter() {
        val auto = intent(0, normalShutterNs = 20_000_000L)
        assertEquals(20_000_000L, auto.referenceShutterNs(2_000_000L))
        assertEquals(20_000_000L, auto.referenceShutterNs(500_000L))
        assertEquals(50_000L, auto.minNs)
    }

    @Test fun stillShutterReferenceFallsBackToTheFirstMatchedFrame() {
        assertEquals(8_000_000L, intent(0).referenceShutterNs(8_000_000L))
        assertEquals(8_000_000L, intent(3, normalShutterNs = -1L).referenceShutterNs(8_000_000L))
        assertEquals(0L, intent(0).referenceShutterNs(0L))
    }

    @Test fun stillCanKeepOnlySmallShutterRoundingBelowTheFloor() {
        val auto = intent(0)
        assertEquals(4_999_001L, auto.shortestAcceptedShutter(20_000_001L, 33_000_000L))
        assertEquals(49_500L, auto.shortestAcceptedShutter(100_000L, 33_000_000L))
        assertEquals(2_999_000L, auto.shortestAcceptedShutter(20_000_000L, 3_000_000L))
        assertEquals(4_999_000L, intent(3).shortestAcceptedShutter(20_000_000L, 33_000_000L))
        assertEquals(0L, intent(2).shortestAcceptedShutter(20_000_000L, 33_000_000L))
        // Highlight metering transmits a 5 EV floor (1/32 of reference shutter) via slot 14.
        val highlight = intent(0, maxDropMilliEv = LoficExposureIntent.HIGHLIGHT_MAX_DROP_MILLI_EV)
        assertEquals(LoficExposureIntent.HIGHLIGHT_MAX_DROP_MILLI_EV, highlight.maxShutterDropMilliEv)
        assertEquals(999_000L, highlight.shortestAcceptedShutter(32_000_000L, 33_000_000L))
    }

    private fun pair(timestamp: Long, matched: Int): Array<Any> =
        arrayOf(ByteArray(7), ByteArray(5), intArrayOf(4, 1, 100, matched), longArrayOf(timestamp, 10_000_000L))

    private fun result(stamp: Long, actual: Long = 40_000_000L, command: Long = 40_000_000L,
                       capture: Boolean = true, iso: Long = 147L) =
        longArrayOf(stamp, actual, 31L, command, iso, if (capture) 1L else 0L)

    @Test fun switchAcceptsFirstConfirmedExposureAfterZeroOneOrTwoDelayedFrames() {
        for (delay in 0..2) {
            val sequence = intent(0).CaptureSequence(40_000_000L, 147, 5_000_000L, 60_000_000L, 100L)
            assertFalse(sequence.accept(result(100), 294, 0))
            assertFalse(sequence.accept(result(101, capture = false), 294, 0))
            assertFalse(sequence.accept(result(102, command = 10_000_000L), 294, 0))
            assertFalse(sequence.accept(result(103, iso = 150), 294, 0))
            assertFalse(sequence.accept(longArrayOf(104L, 40_000_000L), 294, 0))
            for (i in 0 until delay) {
                assertFalse(sequence.accept(result(105L + i, actual = 10_000_000L), 200, i * 40_000_000L))
            }
            for (i in 0..3) {
                val ts = 105L + delay + i
                assertTrue(sequence.accept(result(ts), 294, (delay + i) * 40_000_000L))
                assertFalse(sequence.accept(result(ts), 294, 0))
            }
            assertTrue(sequence.requested)
            assertEquals(147, sequence.acceptedIso)
        }
    }

    @Test fun exactIsoAtAnalogLimitSurvivesPreviewQuantization() {
        // 17 Ultra, Matrix at 12:14:35 and 12:15:13. Both previously timed out.
        for ((ratio, ns) in listOf(995_468L to 50_000_000L, 995_787L to 80_000_000L)) {
            val auto = intent(0, reportedPerRequestPpm = ratio, isoMax = 797)
            assertTrue(auto.requestIso(797) > 799)
            val sequence = auto.CaptureSequence(ns, 797, 15_000_000L, ns + 2_000_000L, 0L)
            fun sample(stamp: Long) = result(stamp, actual = ns, command = ns, iso = 797L)
            assertFalse(sequence.accept(result(1, actual = ns, command = ns, capture = false, iso = 797), 797, 0))
            assertFalse(sequence.accept(result(2, actual = 60_000_000L, command = ns, iso = 797), 797, 0))
            for (i in 3L..6L) assertFalse(sequence.accept(sample(i), 805, 700_000_000L))
            for (i in 7L..10L) assertTrue(sequence.accept(sample(i), 797, 800_000_000L))
            assertEquals(797, sequence.acceptedIso)
            assertTrue(sequence.requested)
        }
    }

    @Test fun sameNumberOnDifferentIsoScalesDoesNotBypassSettling() {
        val auto = intent(0, reportedPerRequestPpm = 2_000_000L)
        val sequence = auto.CaptureSequence(40_000_000L, 200, 5_000_000L, 60_000_000L, 0L)
        assertFalse(sequence.accept(result(1, iso = 200), 200, 0))
        assertTrue(sequence.accept(result(2, iso = 200), 400, 0))
        assertEquals(200, sequence.acceptedIso)
    }

    @Test fun stableHalOverrideCanSupplyFourFramesWithoutMixingInPreviewOrTarget() {
        val sequence = intent(0, reportedPerRequestPpm = 1_000_000L)
            .CaptureSequence(40_000_000L, 147, 5_000_000L, 60_000_000L, 0L)
        for (i in 1L..6L) assertFalse(sequence.accept(result(i, capture = false), 370, 700_000_000L))
        for (i in 7L..9L) assertFalse(sequence.accept(result(i), 370, 700_000_000L))
        for (i in 10L..13L) assertTrue(sequence.accept(result(i), 370, 750_000_000L))
        assertFalse(sequence.requested)
        assertEquals(370, sequence.acceptedIso)
        assertFalse(sequence.accept(result(14), 147, 800_000_000L))
    }

    @Test fun wrongIsoCannotEndAnOtherwiseValidStackOrBecomeAnEarlyFallback() {
        val sequence = intent(0).CaptureSequence(40_000_000L, 147, 5_000_000L, 60_000_000L, 0L)
        for (i in 1L..5L) assertFalse(sequence.accept(result(i), 740, 500_000_000L))
        assertTrue(sequence.accept(result(6), 294, 550_000_000L))
        assertFalse(sequence.accept(result(7), 740, 600_000_000L))
        for (i in 8L..10L) assertTrue(sequence.accept(result(i), 294, 700_000_000L))
        assertTrue(sequence.requested)
    }

    @Test fun shutterCeilingAndLockedAxesAlsoApplyToFallback() {
        val auto = intent(0, normalShutterNs = 60_000_000L, autoShutterMaxNs = 21_000_000L)
        val rounded = auto.CaptureSequence(40_000_000L, 80, 5_000_000L, 40_000_000L, 0L)
        assertTrue(rounded.accept(result(1, actual = 40_000_500L, iso = 80L), 158, 0))
        assertEquals(21_000_000L, auto.shutterLimit())
        val capped = auto.CaptureSequence(20_000_000L, 147, 5_000_000L, auto.shutterLimit(), 0L)
        val s = intent(2).CaptureSequence(40_000_000L, 147, 0L, 100_000_000L, 0L)
        val iso = intent(3).CaptureSequence(40_000_000L, 147, 5_000_000L, 60_000_000L, 0L)
        for (i in 1L..6L) {
            assertFalse(capped.accept(result(i, command = 20_000_000L), 294, 900_000_000L))
            assertFalse(s.accept(result(i, actual = 20_000_000L), 294, 900_000_000L))
            assertFalse(iso.accept(result(i), 740, 900_000_000L))
        }
    }

    @Test fun initialPairUsesConfirmedFollowFrameWithoutFlushingQueue() {
        val first = pair(1L, 0)
        val second = pair(2L, 1)
        val waiting = listOf(first, second).iterator()
        val selected = LoficExposureIntent.initialPair(true, { true }, { error("Follow queue reset") }) {
            waiting.next()
        }
        assertSame(second, selected)
    }

    @Test fun initialPairRearmsSingleCaptureAndKeepsFirstRawPairOnMetadataFailure() {
        val first = pair(1L, 0)
        val second = pair(2L, 0)
        val events = mutableListOf<String>()
        val waiting = listOf(first, second).iterator()
        val selected = LoficExposureIntent.initialPair(false, { true }, { events += "request" }) {
            events += "wait"
            waiting.next()
        }
        assertEquals(listOf("wait", "request", "wait"), events)
        assertSame(first, selected)
        assertFalse(LoficExposureIntent.hasMatchedExposure(first))
    }

    @Test fun initialPairKeepsFirstRawPairWhenFollowTimesOut() {
        val first = pair(1L, 0)
        val waiting = listOf(first, null).iterator()
        val selected = LoficExposureIntent.initialPair(true, { true }, { error("Follow queue reset") }) {
            waiting.next()
        }
        assertSame(first, selected)
    }

    @Test fun initialPairDoesNotRetryWhenAlreadyMatchedOrSessionClosed() {
        val matched = pair(1L, 1)
        val unconfirmed = pair(2L, 0)
        fun readFirst(first: Array<Any>?, active: Boolean): Array<Any>? {
            val waiting = listOf(first).iterator()
            return LoficExposureIntent.initialPair(false, { active }, { error("Unexpected RAW request") }) {
                waiting.next()
            }
        }
        assertSame(matched, readFirst(matched, true))
        assertSame(unconfirmed, readFirst(unconfirmed, false))
        assertNull(readFirst(null, false))
    }

    @Test fun staleOrIncompleteResultsCannotSettleAnExposure() {
        fun accepts(matched: Int, iso: Int = 100, exposure: Long = 10_000_000L) =
            LoficExposureIntent.hasMatchedExposure(intArrayOf(4096, 3072, iso, matched), longArrayOf(1L, exposure))
        assertTrue(accepts(1))
        assertFalse(accepts(0))
        assertFalse(accepts(1, iso = 0))
        assertFalse(accepts(1, exposure = 0L))
    }

    @Test fun multiFrameStackContinuesWithoutGyroAndShortExposuresMeasureSwing() {
        assertTrue(LoficExposureIntent.shouldContinueBurst(4, hasGyroSwing = false))
        assertTrue(LoficExposureIntent.shouldContinueBurst(4, hasGyroSwing = true))
        assertFalse(LoficExposureIntent.shouldContinueBurst(1, hasGyroSwing = false))
        assertTrue(LoficExposureIntent.shouldContinueBurst(1, hasGyroSwing = true))

        // 200 Hz (5 ms) gyroscope samples around 1.0 s with constant 0.2 rad/s turn rate on X.
        val n = 10
        val stamps = LongArray(n) { 1_000_000_000L + it * 5_000_000L }
        val rates = arrayOf(FloatArray(n) { 0.2f }, FloatArray(n), FloatArray(n))
        // Short exposure (4.555 ms, < 5 ms gyro period -> 0 interior samples) must still return a real swing.
        val shortSwing = requireNotNull(LoficMotion.swingOver(stamps, rates, 0, n, 1_010_200_000L, 1_014_755_000L))
        assertEquals(0.2 * 0.004555, shortSwing, 1e-6)
        // Very fast daylight shutter (0.5 ms) also returns a real swing.
        val fastSwing = requireNotNull(LoficMotion.swingOver(stamps, rates, 0, n, 1_020_100_000L, 1_020_600_000L))
        assertEquals(0.2 * 0.0005, fastSwing, 1e-6)
        // Longer exposure (20 ms, 4 interior samples) integrates across samples.
        val longSwing = requireNotNull(LoficMotion.swingOver(stamps, rates, 0, n, 1_005_000_000L, 1_025_000_000L))
        assertEquals(0.2 * 0.020, longSwing, 1e-6)
        // Exposure completely outside the recorded gyro window still returns null.
        assertNull(LoficMotion.swingOver(stamps, rates, 0, n, 2_000_000_000L, 2_005_000_000L))
    }
}
