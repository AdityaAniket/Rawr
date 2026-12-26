package com.rawr.camera.night

import kotlin.math.abs
import kotlin.math.ln
import kotlin.math.log2
import kotlin.math.roundToInt

// Rawr 17U fork: Night mode from apos-fandango's rawr-xiaomi14u (Dec 4-5, Night P1 and later: the planner, settings and
// run state as there). The lens constants are the 14 Ultra's 1x; on the 17 Ultra the 1x is close (about f/1.67, 8.7 mm),
// so the NPF shutter still lands on 15 s.

/** Night mode plans: Auto picks Low light or Astro from the scene. */
/** Dec 4 (user): tripod only; handheld night stays in Photo / Pro with merge (more frames, DCG). */
enum class NightPlan(val label: String, val family: NightFamily = NightFamily.Sky) {
    Auto("AUTO"), LowLight("LOW LIGHT"), Astro("ASTRO"),
    /**
     * STAR TRAILS (from apos-fandango's Rawr X14U, Dec 17-18): long frames one after another for the TIME or until
     * stopped, each added to a running combine as it comes in (stars draw their arcs, sky and ground averaged, frames put
     * back by the ground); the build-up shows on the viewfinder. Tripod.
     */
    StarTrails("STAR TRAILS"),
    // Rawr 17U fork: LONG mode, from apos-fandango's rawr-xiaomi14u (Motion / Long exp., Dec 10-12).
    /** Frames averaged (water, clouds, people smoothed; one long exposure). Handheld in daylight, a tripod in the dark. */
    Smooth("SMOOTH", NightFamily.Motion),
    /** Each pixel's brightest moment where something passed (car lights, trails), else the average. Tripod. */
    Trails("TRAILS", NightFamily.Motion);

    companion object {
        fun of(family: NightFamily): List<NightPlan> = entries.filter { it.family == family }
    }
}

/**
 * Rawr 17U fork: the two modes on the mode bar that share the Night machinery (planner, run, stop): NIGHT (Sky) and
 * LONG (Motion, long exposure). From apos-fandango's rawr-xiaomi14u (NightFamily, Dec 10).
 */
enum class NightFamily { Sky, Motion }

/** What a Night shot will take: [frames] equal frames of [frameShutterS] at [iso]. */
data class NightShot(
    /** Auto resolved to Low light or Astro. */
    val plan: NightPlan,
    val frameShutterS: Double,
    val iso: Int,
    val frames: Int,
    /** LONG (from apos-fandango's rawr-xiaomi14u): Light trails in a scene too bright for frames past 1/5 s. */
    val tooBright: Boolean = false,
) {
    /**
     * The time the frames cover. Short frames (daylight Smooth) come from the viewfinder's stream, one every 1/30 s at
     * least, so they cover more than their shutters add up to.
     */
    val totalS: Double get() = maxOf(frameShutterS, NightPlanner.VIEWFINDER_FRAME_S) * frames

    /**
     * From apos-fandango's rawr-xiaomi14u (Dec 12): daylight Smooth's short viewfinder frames are taken in the hand; the
     * stacker lines each up with the middle one before averaging (a tripod run's frames are averaged as they are).
     */
    val handheld: Boolean get() = plan == NightPlan.Smooth && !tooBright && frameShutterS <= NightPlanner.VIEWFINDER_MAX_S + 1e-9
}

/**
 * The Night planner (pure, so it can be tested). The scene comes in as the viewfinder's own exposure: the shutter and
 * ISO the camera's AE settled on ([meteredShutterS] x [meteredIso], with its EV bias already in). A Night frame keeps
 * that exposure (shutter x ISO), spread over a longer shutter at a lower ISO.
 *
 * - **Astro:** the frame shutter is capped by the NPF rule t = (35 N + 30 p) / f (stars stay points): 1x f/1.63,
 *   f = 8.7 mm, 12 MP pitch 3.2 µm → 17.6 s, taken as 15 s. ISO from the scene, 800-3200. Frames fill the time
 *   (Auto = 4 min).
 * - **Low light:** the shortest frame that reaches base-ish ISO (100-800), at most 8 s; 8 frames on Auto.
 * - **Auto:** Astro when the scene is darker than about EV100 -1 (moonless or moonlit landscapes), else Low light.
 */
object NightPlanner {
    /** Frame shutters offered (seconds). */
    val SHUTTERS = listOf(0.25, 0.5, 1.0, 2.0, 3.0, 4.0, 6.0, 8.0, 10.0, 13.0, 15.0, 20.0, 25.0, 30.0)
    /** ISO steps (1/3 stop). */
    val ISOS = listOf(50, 64, 80, 100, 125, 160, 200, 250, 320, 400, 500, 640, 800, 1000, 1250, 1600, 2000, 2500, 3200, 4000, 5000, 6400)
    /** TIME choices (seconds); 0 = Auto. */
    val TIMES = listOf(0, 30, 60, 120, 240, 360)
    const val ASTRO_AUTO_TIME_S = 240
    const val LOW_LIGHT_AUTO_FRAMES = 8
    const val MIN_FRAMES = 4
    /** Native burst limit (capture journal). */
    const val MAX_FRAMES = 30
    const val LOW_LIGHT_MAX_FRAME_S = 8.0
    /** Darker than this (EV at ISO 100) is a sky for stars. */
    const val ASTRO_BELOW_EV100 = -1.0

    // ---- LONG (Motion), from apos-fandango's rawr-xiaomi14u (Dec 10-12) ----
    /** LENGTH choices (seconds), per plan. */
    val SMOOTH_LENGTHS = listOf(1, 2, 5, 10, 30)
    val TRAILS_LENGTHS = listOf(5, 10, 20, 30, 60)
    const val SMOOTH_DEFAULT_S = 5
    const val TRAILS_DEFAULT_S = 20
    /** Motion frame shutters (seconds): longer than the viewfinder's 1/5 s, up to 4 s. */
    val MOTION_SHUTTERS = listOf(0.25, 1.0 / 3.0, 0.5, 0.6, 0.8, 1.0, 1.3, 1.6, 2.0, 2.5, 3.0, 4.0)
    const val MOTION_ISO_MIN = 50
    const val MOTION_ISO_MAX = 3200  // a short Smooth in the dark needs it (1 s = four 1/4 s frames)
    /** The viewfinder's frame time (30 fps): short frames come one per this at the fastest. */
    const val VIEWFINDER_FRAME_S = 1.0 / 30.0
    /** Frames up to this are the viewfinder's own (ViewfinderExposure.h kViewfinderShutterMaxNs). */
    const val VIEWFINDER_MAX_S = 0.2

    // ---- STAR TRAILS, from apos-fandango's Rawr X14U (Dec 17) ----
    /** TIME: 10 / 20 / 30 min / 1 h, or 0 = until stopped (the shutter, or the phone at 45 °C). */
    val STAR_TRAILS_TIMES = listOf(600, 1200, 1800, 3600, 0)
    const val STAR_TRAILS_DEFAULT_S = 1200
    /** Frames of 10 s (stars move ~2 px a frame on the 1x: round dots in a continuous line). */
    const val STAR_TRAILS_FRAME_S = 10.0
    /** ISO 800 at most (his moonlit test: the sky at 1.5% of clip); a brighter sky gets less, down to 100. */
    const val STAR_TRAILS_ISO = 800
    /**
     * Rawr 17U fork (Dec 19): down to the 1x's lowest, ISO 50 (his 100 on the 14U): a city sky keeps its 10 s frames
     * at ISO 64 instead of going to shorter ones at 100.
     */
    const val STAR_TRAILS_ISO_MIN = 50
    /**
     * The probe at the press (from apos-fandango's Rawr X14U, Dec 9 / Dec 17, his trailsForProbe): the sky's median
     * kept at 5% of clip at most (his clear nights 2-3%), and too bright when even the shortest frame at ISO 100 is
     * over half of clip. Rawr 17U fork, Dec 19 test: a city sky planned at ISO 800 came out grey with the walls white.
     */
    const val STAR_TRAILS_SKY_TARGET = 0.05
    const val STAR_TRAILS_TOO_BRIGHT = 0.5
    /**
     * Rawr 17U fork (Paulo, Dec 25, a beach under a full moon with the hotel's lights): STAR TRAILS' ISO comes down until
     * the sky is at 1.5% of clip. At 4.1% (ISO 160) the build-up was very light from the first frame; at 1.3% (ISO 50, by
     * hand) the photo was right. Only past [STAR_TRAILS_SKY_TARGET] at the lowest ISO do the frames get shorter: each one
     * leaves a gap in the trails.
     */
    const val STAR_TRAILS_ISO_TARGET = 0.015
    /** Rawr 17U fork (Dec 19 test, 60 x 10 s in 11.8 min): what each frame takes past its exposure (saved, next asked). */
    const val STAR_TRAILS_FRAME_GAP_S = 1.8
    /** The run's real length: the frames plus the time between them (0 = until stopped). */
    fun trailsWallS(shot: NightShot): Double = shot.frames * (shot.frameShutterS + STAR_TRAILS_FRAME_GAP_S)

    /** The TIME / LENGTH choices for a plan (seconds; Night's 0 = Auto). */
    fun times(plan: NightPlan): List<Int> = when (plan) {
        NightPlan.Smooth -> SMOOTH_LENGTHS
        NightPlan.Trails -> TRAILS_LENGTHS
        NightPlan.StarTrails -> STAR_TRAILS_TIMES
        else -> TIMES
    }
    fun defaultTime(plan: NightPlan): Int = when (plan) {
        NightPlan.Smooth -> SMOOTH_DEFAULT_S
        NightPlan.Trails -> TRAILS_DEFAULT_S
        NightPlan.StarTrails -> STAR_TRAILS_DEFAULT_S
        else -> 0
    }

    /**
     * LONG: the scene's exposure (metered, EV in; no Night lift) spread over the longest frame the lowest ISO allows,
     * frames back to back to fill the LENGTH. Frames past the viewfinder's 1/5 s go through the burst taken after the
     * press (tripod). A scene too bright for 1/4 s at ISO 50: Smooth stacks short frames from the viewfinder's stream
     * at the scene's own exposure (handheld; about a second at 30 frames, whatever the LENGTH); Light trails need the
     * dark ([NightShot.tooBright]). Smooth keeps at least 4 frames in the length, Light trails at least 3.
     */
    private fun planMotion(asked: NightPlan, timeS: Int, exposure: Double, maxShutterS: Double): NightShot {
        val length = (if (timeS > 0) timeS else defaultTime(asked)).toDouble()
        val minFrames = if (asked == NightPlan.Smooth) 4 else 3
        val longest = exposure / MOTION_ISO_MIN  // the frame at the lowest ISO
        if (longest < MOTION_SHUTTERS.first()) {
            if (asked == NightPlan.Trails) return NightShot(asked, MOTION_SHUTTERS.first(), MOTION_ISO_MIN, 0, tooBright = true)
            val shutter = minOf(longest, VIEWFINDER_MAX_S)
            val iso = nearestIso(exposure / shutter, MOTION_ISO_MIN, MOTION_ISO_MAX)
            val frames = (length / maxOf(shutter, VIEWFINDER_FRAME_S)).roundToInt().coerceIn(minFrames, MAX_FRAMES)
            return NightShot(asked, shutter, iso, frames)
        }
        // Rawr 17U fork: also within the longest shutter the lens takes now.
        val cap = minOf(longest, length / minFrames, MOTION_SHUTTERS.last(), maxShutterS)
        val shutter = MOTION_SHUTTERS.lastOrNull { it <= cap + 1e-9 } ?: MOTION_SHUTTERS.first()
        val iso = nearestIso(exposure / shutter, MOTION_ISO_MIN, MOTION_ISO_MAX)
        return NightShot(asked, shutter, iso, (length / shutter).roundToInt().coerceIn(2, MAX_FRAMES))
    }

    /** NPF rule (seconds) for a lens: aperture N, pixel pitch in µm, real focal length in mm. */
    fun npfSeconds(fNumber: Double, pitchUm: Double, focalMm: Double): Double = (35.0 * fNumber + 30.0 * pitchUm) / focalMm

    /** The 1x (LYT-900, 12 MP binned): 17.6 s. */
    val ASTRO_NPF_S = npfSeconds(1.63, 3.2, 8.7)

    /** Scene brightness as EV at ISO 100. */
    fun ev100(fNumber: Double, shutterS: Double, iso: Int): Double =
        log2(fNumber * fNumber / shutterS) - log2(iso / 100.0)

    fun plan(
        asked: NightPlan,
        timeS: Int,
        fNumber: Double,
        meteredShutterS: Double,
        meteredIso: Int,
        /**
         * Rawr 17U fork: the longest shutter the lens takes now (the 17U's 1x advertises 1 s unless its profile allows
         * longer). Frames stay within it; the ISO makes up the rest (Dec 6 test: 8 s planned, 1 s taken, 3 stops dark).
         */
        maxShutterS: Double = Double.MAX_VALUE,
        /** Rawr 17U fork: the viewfinder's AE sat at its limit (highest ISO at its longest shutter): darker than metered. */
        meterAtLimit: Boolean = false,
        /**
         * Rawr 17U fork (Paulo, Dec 24): the ISO set by hand (M or I), taken as it is by ASTRO and STAR TRAILS. It was
         * read as the meter's: ASTRO still shot at ISO 800, STAR TRAILS took ISO 50 at night for a bright scene.
         */
        handIso: Int? = null,
    ): NightShot {
        if (asked.family == NightFamily.Motion) return planMotion(asked, timeS, meteredShutterS * meteredIso, maxShutterS)
        // Rawr 17U fork (Paulo, Dec 6): brighter than the viewfinder's own exposure. Rawr AE keeps dim scenes dark
        // (Night Look Natural); NIGHT takes them as Bright would (half that darkening back), and a meter at its limit
        // gets 2 EV more.
        val lift = brightenEv(ev100(fNumber, meteredShutterS, meteredIso), meterAtLimit)
        val exposure = meteredShutterS * meteredIso * Math.pow(2.0, lift)  // shutter x ISO the shot is given
        val longest = maxShutterS.coerceAtLeast(SHUTTERS.first())
        val plan = when (asked) {
            NightPlan.Auto -> if (ev100(fNumber, meteredShutterS, meteredIso) < ASTRO_BELOW_EV100) NightPlan.Astro
                else NightPlan.LowLight
            else -> asked
        }
        return when (plan) {
            // STAR TRAILS (from apos-fandango's Rawr X14U): 10 s frames (or the longest the lens takes) at ISO 800, as
            // his; a bright sky (moon, twilight, city glow) gets less, down to ISO 100 (his probe does this from a
            // test frame; here the meter does: the frame up to 5 stops over the meter's grey, which Rawr AE keeps dark
            // at night; vstar1, a dark room metered at 1/17 s ISO 3188: 2 stops over gave ISO 125 and a black photo).
            // Frames = 0: until stopped. Too bright when ISO 100 would still be more than 5 stops over.
            NightPlan.StarTrails -> {
                val shutter = SHUTTERS.last { it <= minOf(STAR_TRAILS_FRAME_S, longest) + 1e-9 }
                val want = exposure / shutter
                val iso = nearestIso(want * 32.0, STAR_TRAILS_ISO_MIN,
                    if (shutter < STAR_TRAILS_FRAME_S - 1e-9) 3200 else STAR_TRAILS_ISO)
                val frames = if (timeS > 0) (timeS / shutter).roundToInt().coerceAtLeast(1) else 0
                if (handIso != null) NightShot(plan, shutter, handIso, frames)
                else NightShot(plan, shutter, iso, frames, tooBright = want < STAR_TRAILS_ISO_MIN / 32.0)
            }
            NightPlan.Astro -> {
                val shutter = SHUTTERS.last { it <= minOf(ASTRO_NPF_S, longest) }
                val iso = handIso ?: nearestIso(exposure / shutter, 800, if (shutter < ASTRO_NPF_S - 3.0) 6400 else 3200)
                val time = if (timeS > 0) timeS else ASTRO_AUTO_TIME_S
                NightShot(plan, shutter, iso, (time / shutter).roundToInt().coerceIn(MIN_FRAMES, MAX_FRAMES))
            }
            else -> {
                // The shortest frame that gets to ISO 100 or below, else the longest allowed with the ISO it needs.
                val cap = minOf(LOW_LIGHT_MAX_FRAME_S, longest)
                val shutter = SHUTTERS.firstOrNull { it <= cap && exposure / it <= 100.0 }
                    ?: SHUTTERS.last { it <= cap }
                // A lens capped short of the frame Low light wants may need more than ISO 800.
                val iso = nearestIso(exposure / shutter, 50, if (shutter < LOW_LIGHT_MAX_FRAME_S) 3200 else 800)
                val frames = if (timeS > 0) (timeS / shutter).roundToInt() else LOW_LIGHT_AUTO_FRAMES
                NightShot(NightPlan.LowLight, shutter, iso, frames.coerceIn(MIN_FRAMES, MAX_FRAMES))
            }
        }
    }

    /** Rawr AE's Natural night key (RawrAutoExposure.h nightKeyOffsetEv: day EV100 7, night 0, -1.7 EV), <= 0. */
    fun naturalNightKeyEv(ev100: Double): Double {
        val x = ((7.0 - ev100) / 7.0).coerceIn(0.0, 1.0)
        return x * x * (3.0 - 2.0 * x) * -1.7
    }

    /** EV NIGHT adds over the metered exposure: half the Natural darkening back, +2 EV when the meter was at its limit. */
    fun brightenEv(ev100: Double, meterAtLimit: Boolean): Double =
        -0.5 * naturalNightKeyEv(ev100) + if (meterAtLimit) METER_LIMIT_LIFT_EV else 0.0

    const val METER_LIMIT_LIFT_EV = 2.0

    /**
     * STAR TRAILS after the probe (from apos-fandango's Rawr X14U, Dec 17, his trailsForProbe): [probeKeyRelEv] is a
     * viewfinder frame's scene median (log2 luma relative to its clip) at [probeShutterS] x [probeIso]. Its level in the
     * planned frame follows from the exposure ratio; over [target] the ISO comes down first (to [STAR_TRAILS_ISO_MIN]),
     * then the frame, and the frames fill the same TIME. A dark sky keeps the plan. Returns the shot and the level.
     *
     * Rawr 17U fork (Dec 24): ASTRO too. Its ISO never went under 800, so a moonlit beach came out as daylight (the sky
     * at about half of clip in each 15 s frame).
     */
    fun trailsForProbe(
        shot: NightShot,
        probeShutterS: Double,
        probeIso: Double,
        probeKeyRelEv: Double,
        target: Double = STAR_TRAILS_SKY_TARGET,
    ): Pair<NightShot, Double> {
        if (probeShutterS <= 0.0 || probeIso <= 0.0 || !probeKeyRelEv.isFinite()) return shot to Double.NaN
        val predicted = Math.pow(2.0, probeKeyRelEv) * shot.frameShutterS * shot.iso / (probeShutterS * probeIso)
        val isoTarget = if (shot.plan == NightPlan.StarTrails) minOf(target, STAR_TRAILS_ISO_TARGET) else target
        if (predicted <= isoTarget) return shot to predicted
        val want = shot.frameShutterS * shot.iso * target / predicted
        val iso = ISOS.filter { it in STAR_TRAILS_ISO_MIN..shot.iso }
            .lastOrNull { want * (isoTarget / target) / it >= shot.frameShutterS }
            ?: STAR_TRAILS_ISO_MIN
        val shutter = if (want / iso >= shot.frameShutterS) shot.frameShutterS
            else SHUTTERS.lastOrNull { it <= want / iso } ?: SHUTTERS.first()
        val time = shot.frames * shot.frameShutterS
        val astro = shot.plan == NightPlan.Astro
        val frames = if (shot.frames > 0) (time / shutter).roundToInt().let {
            if (astro) it.coerceIn(MIN_FRAMES, MAX_FRAMES) else it.coerceAtLeast(1)
        } else 0
        val level = predicted * (shutter * iso) / (shot.frameShutterS * shot.iso)
        return NightShot(shot.plan, shutter, iso, frames, tooBright = !astro && level > STAR_TRAILS_TOO_BRIGHT) to level
    }

    private fun nearestIso(want: Double, min: Int, max: Int): Int =
        ISOS.filter { it in min..max }.minBy { abs(ln(it / want.coerceAtLeast(1.0))) }

    /** "15\"", "1/4", "2\"" as on the readout row. */
    fun shutterLabel(s: Double): String = when {
        s >= 1.0 -> "${if (s % 1.0 == 0.0) s.toInt().toString() else s.toString()}\""
        // LONG's 0.6 / 0.8 s: a fraction only when it is one ("1/3"), else tenths ("0.6\"").
        s < 0.25 || abs(1.0 / s - (1.0 / s).roundToInt()) < 0.05 -> "1/${(1.0 / s).roundToInt()}"
        else -> "${"%.1f".format(java.util.Locale.ROOT, s)}\""
    }

    /**
     * The viewfinder readout back to seconds ("1/30", "1/33k", "0.8s", "15s"; ExposureFormat), for the plan shown
     * before the press. Null when it isn't a shutter speed (an angle, a blank).
     */
    fun parseShutterLabel(label: String?): Double? {
        val t = label?.trim()?.lowercase() ?: return null
        return when {
            t.startsWith("1/") -> t.removePrefix("1/").let { d ->
                if (d.endsWith("k")) d.dropLast(1).toDoubleOrNull()?.let { 1.0 / (it * 1000.0) }
                else d.toDoubleOrNull()?.let { 1.0 / it }
            }
            t.endsWith("s") -> t.dropLast(1).toDoubleOrNull()
            else -> null
        }?.takeIf { it > 0.0 && it.isFinite() }
    }

    /** "16 × 15\"" as on the plan plate. */
    fun shotLabel(shot: NightShot): String =
        "${if (shot.frames <= 0) "∞" else shot.frames} × ${shutterLabel(shot.frameShutterS)}"

    /** "4:00" */
    fun durationLabel(s: Double): String {
        if (s < 10.0) return "%.1f s".format(java.util.Locale.ROOT, s)
        val t = s.roundToInt()
        return "${t / 60}:${(t % 60).toString().padStart(2, '0')}"
    }
}
