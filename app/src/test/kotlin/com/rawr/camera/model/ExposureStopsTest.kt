package com.rawr.camera.model

import com.rawr.camera.model.ExposureStops.dial
import com.rawr.camera.model.ExposureStops.nearestIndex
import com.rawr.camera.model.ExposureStops.steppedFrom
import com.rawr.camera.settings.model.ExposureStep
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertSame
import kotlin.test.assertTrue

/** Rawr 17U fork: the ISO and shutter lists the capture screen's controls step through. */
class ExposureStopsTest {
    private fun cap(ids: List<Pair<String, String>>) = DiscreteExposureCapability(
        ids.map { ExposureCandidate(it.first, it.second) }, emptySet(), ids.first().first)
    private fun iso(vararg v: Int) = cap(v.map { "iso:$it" to "$it" })
    private fun labels(c: DiscreteExposureCapability) = c.candidates.map { it.displayLabel }

    /** A dense list as the camera's: 24 to a stop, with the standard values in it. */
    private val denseIso = iso(*((0..216).map { Math.round(50 * Math.pow(2.0, it / 24.0)).toInt() } +
        ExposureStops.isoThirds + ExposureStops.isoHalves).filter { it in 50..25600 }.distinct().sorted().toIntArray())
    private val denseShutter = ((ExposureStops.shutterThirds + ExposureStops.shutterHalves + ExposureStops.shutterMains +
        listOf(7_000_000L, 9_000_000L)).filter { it in 125_000L..8_000_000_000L }.distinct().sorted())
        .let { v -> cap(v.map { "ss:$it" to ExposureFormat.formatShutterNs(it) }) }

    @Test fun isoInThirdsIsTheStandardScale() = assertEquals(
        ("50 64 80 100 125 160 200 250 320 400 500 640 800 1000 1250 1600 2000 2500 3200 4000 5000 6400 8000 10000 " +
            "12800 16000 20000 25600").split(' '), labels(denseIso.dial(ExposureStep.Third)))

    @Test fun shutterInThirdsIsTheStandardScale() = assertEquals(
        ("1/8000 1/6400 1/5000 1/4000 1/3200 1/2500 1/2000 1/1600 1/1250 1/1000 1/800 1/640 1/500 1/400 1/320 1/250 " +
            "1/200 1/160 1/125 1/100 1/80 1/60 1/50 1/40 1/30 1/25 1/20 1/15 1/13 1/10 1/8 1/6 1/5 1/4 1/3 1/2.5 0.5s " +
            "0.6s 0.8s 1s 1.3s 1.6s 2s 2.5s 3.2s 4s 5s 6s 8s").split(' '),
        labels(denseShutter.dial(ExposureStep.Third)).map { it.replace(',', '.') })

    @Test fun isoInHalves() = assertEquals("50 70 100 140 200 280 400 560 800 1100 1600".split(' '),
        labels(denseIso.dial(ExposureStep.Half)).take(11))

    @Test fun fineEvAndVideoKeepTheirList() {
        assertSame(denseIso, denseIso.dial(ExposureStep.Fine))
        val ev = cap(listOf("ev:-1" to "-0.3", "ev:0" to "0.0", "ev:1" to "+0.3"))
        assertSame(ev, ev.dial(ExposureStep.Half))
        val video = cap(listOf("ssa:90" to "90", "ssa:180" to "180", "ssa:360" to "360"))
        assertSame(video, video.dial(ExposureStep.Third))
    }

    @Test fun theCamerasOwnEndsStay() =
        assertEquals(listOf("55", "64", "80", "100", "125", "160", "195"),
            labels(iso(55, 60, 64, 80, 90, 100, 125, 140, 160, 195).dial(ExposureStep.Third)))

    @Test fun stepsFromAValueBetweenTwoStandardOnes() {
        val dial = denseIso.dial(ExposureStep.Third)
        fun at(i: Int) = dial.candidates[i].displayLabel
        assertEquals("100", at(dial.nearestIndex("iso:103")))
        assertEquals("125", at(dial.steppedFrom("iso:103", 1)))
        assertEquals("100", at(dial.steppedFrom("iso:103", -1)))
        assertEquals("125", at(dial.steppedFrom("iso:119", 1)))
        assertEquals("160", at(dial.steppedFrom("iso:125", 1)))
        assertEquals("50", at(dial.steppedFrom("iso:50", -1)))
    }

    @Test fun fullStopsAreMarkedForTheLabels() {
        val dial = denseIso.dial(ExposureStep.Third)
        assertTrue(listOf("iso:100", "iso:12800", "iso:25600").all { it in dial.fullStopAnchorIds })
        assertEquals(10, dial.fullStopAnchorIds.size)
    }
}
