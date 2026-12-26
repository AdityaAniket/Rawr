package com.rawr.camera.model

import com.rawr.camera.settings.model.ExposureStep
import kotlin.math.abs
import kotlin.math.log2

/**
 * Rawr 17U fork (asked for by iG0Lka): the standard ISO and shutter scales, in third and half stops, and the short list
 * the capture screen's controls step through ([dial]). The camera's own list stays dense (1/24 stop): it is what the
 * live values are read against, and what Settings > Exposure > ISO and Shutter Steps > Fine gives.
 */
object ExposureStops {
    val isoThirds = listOf(25, 32, 40, 50, 64, 80, 100, 125, 160, 200, 250, 320, 400, 500, 640, 800, 1000, 1250, 1600, 2000,
        2500, 3200, 4000, 5000, 6400, 8000, 10000, 12800, 16000, 20000, 25600, 32000, 40000, 51200)
    val isoHalves = listOf(25, 35, 50, 70, 100, 140, 200, 280, 400, 560, 800, 1100, 1600, 2200, 3200, 4500, 6400, 9000,
        12800, 18000, 25600, 36000, 51200)
    private val isoFulls = setOf(25, 50, 100, 200, 400, 800, 1600, 3200, 6400, 12800, 25600, 51200)

    val shutterThirds: List<Long> = shutters(
        listOf(64000.0, 50000.0, 40000.0, 32000.0, 25000.0, 20000.0, 16000.0, 13000.0, 10000.0, 8000.0, 6400.0, 5000.0,
            4000.0, 3200.0, 2500.0, 2000.0, 1600.0, 1250.0, 1000.0, 800.0, 640.0, 500.0, 400.0, 320.0, 250.0, 200.0, 160.0,
            125.0, 100.0, 80.0, 60.0, 50.0, 40.0, 30.0, 25.0, 20.0, 15.0, 13.0, 10.0, 8.0, 6.0, 5.0, 4.0, 3.0, 2.5, 2.0),
        listOf(.6, .8, 1.0, 1.3, 1.6, 2.0, 2.5, 3.2, 4.0, 5.0, 6.0, 8.0, 10.0, 13.0, 15.0, 20.0, 25.0, 30.0, 40.0, 50.0, 60.0,
            80.0, 100.0, 120.0, 160.0, 200.0, 240.0)
    )
    val shutterHalves: List<Long> = shutters(
        listOf(64000.0, 45000.0, 32000.0, 23000.0, 16000.0, 11000.0, 8000.0, 6000.0, 4000.0, 3000.0, 2000.0, 1500.0, 1000.0,
            750.0, 500.0, 350.0, 250.0, 180.0, 125.0, 90.0, 60.0, 45.0, 30.0, 20.0, 15.0, 10.0, 8.0, 6.0, 4.0, 3.0, 2.0),
        listOf(.7, 1.0, 1.5, 2.0, 3.0, 4.0, 6.0, 8.0, 10.0, 15.0, 20.0, 30.0, 45.0, 60.0, 90.0, 120.0, 180.0, 240.0)
    )
    private val shutterFulls: Set<Long> = shutters(
        listOf(64000.0, 32000.0, 16000.0, 8000.0, 4000.0, 2000.0, 1000.0, 500.0, 250.0, 125.0, 60.0, 30.0, 15.0, 8.0, 4.0, 2.0),
        listOf(1.0, 2.0, 4.0, 8.0, 15.0, 30.0, 60.0, 120.0, 240.0)
    ).toSet()

    /** 1/120: a third-stop list has no room for it, the dense one keeps it for 60 Hz lighting. */
    val shutterMains: List<Long> = shutters(listOf(120.0), emptyList())

    /** A camera's own shortest or longest value this close to a standard one takes its place on the dial (stops). */
    private const val END_GAP = .12

    private fun shutters(denominators: List<Double>, seconds: List<Double>): List<Long> =
        denominators.map { (1_000_000_000.0 / it).toLong() } + seconds.map { (it * 1_000_000_000.0).toLong() }

    private fun stops(id: String): Double? =
        id.substringAfter(':', "").toDoubleOrNull()?.takeIf { it > 0.0 }?.let(::log2)

    private fun standard(id: String, step: ExposureStep): Boolean {
        val value = id.substringAfter(':', "").toLongOrNull() ?: return false
        return if (id.startsWith("iso:")) value.toInt() in (if (step == ExposureStep.Half) isoHalves else isoThirds)
        else value in (if (step == ExposureStep.Half) shutterHalves else shutterThirds)
    }

    /** True for a full stop of the standard scales: the ones a dial labels. */
    fun isFull(id: String): Boolean {
        val value = id.substringAfter(':', "").toLongOrNull() ?: return false
        return if (id.startsWith("iso:")) value.toInt() in isoFulls else id.startsWith("ss:") && value in shutterFulls
    }

    /**
     * What the controls step through: this list's standard values of [step] and the camera's own two ends. The same list
     * for Fine, EV and the video shutter's angles.
     */
    fun DiscreteExposureCapability.dial(step: ExposureStep): DiscreteExposureCapability {
        if (step == ExposureStep.Fine) return this
        val first = candidates.first().id
        val last = candidates.last().id
        if (!(first.startsWith("iso:") || first.startsWith("ss:")) || candidates.size < 3) return this
        val low = stops(first) ?: return this
        val high = stops(last) ?: return this
        val kept = candidates.filter { c ->
            c.id == first || c.id == last || (standard(c.id, step) &&
                stops(c.id)?.let { it - low > END_GAP && high - it > END_GAP } == true)
        }
        return DiscreteExposureCapability(
            candidates = kept,
            fullStopAnchorIds = kept.map { it.id }.filterTo(mutableSetOf(), ::isFull),
            initialCandidateId = kept[kept.nearest(initialCandidateId)].id
        )
    }

    /** The place of [id] on this list, or of the value closest to it in stops. */
    fun DiscreteExposureCapability.nearestIndex(id: String): Int =
        indexOf(id).takeIf { it >= 0 } ?: candidates.nearest(id)

    private fun List<ExposureCandidate>.nearest(id: String): Int {
        val want = stops(id) ?: return 0
        return indices.minByOrNull { i -> stops(this[i].id)?.let { abs(it - want) } ?: Double.MAX_VALUE } ?: 0
    }

    /** [clicks] steps along from [id]: from between two values, the first step goes to the next one that way. */
    fun DiscreteExposureCapability.steppedFrom(id: String, clicks: Int): Int {
        val near = nearestIndex(id)
        val want = stops(id)
        val at = stops(candidates[near].id)
        val passed = when {
            indexOf(id) >= 0 || want == null || at == null -> 0
            clicks > 0 && at > want -> -1
            clicks < 0 && at < want -> 1
            else -> 0
        }
        return (near + clicks + passed).coerceIn(0, candidates.lastIndex)
    }
}
