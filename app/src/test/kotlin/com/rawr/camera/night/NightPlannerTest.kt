package com.rawr.camera.night

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class NightPlannerTest {
    @Test fun npfForTheOneX() {
        assertEquals(17.6, NightPlanner.ASTRO_NPF_S, 0.1)
    }

    @Test fun darkSkyIsAstroWithFifteenSecondFrames() {
        // Viewfinder at its 1/5 s cap and ISO 6400: EV100 about -3.
        val shot = NightPlanner.plan(NightPlan.Auto, 0, 1.63, 0.2, 6400)
        assertEquals(NightPlan.Astro, shot.plan)
        assertEquals(15.0, shot.frameShutterS, 0.0)
        assertEquals(16, shot.frames)  // 4 min
        assertTrue(shot.iso in 800..3200)
    }

    @Test fun cityNightIsLowLightAtLowIso() {
        // 1/10 s at ISO 800: EV100 about +2.
        val shot = NightPlanner.plan(NightPlan.Auto, 0, 1.63, 0.1, 800)
        assertEquals(NightPlan.LowLight, shot.plan)
        assertTrue(shot.iso <= 100)
        // Rawr 17U fork: NIGHT adds ~0.7 EV here (half the Natural night key): 132 / 2 s → ISO 64.
        assertEquals(2.0, shot.frameShutterS, 0.0)
        assertEquals(NightPlanner.LOW_LIGHT_AUTO_FRAMES, shot.frames)
    }

    @Test fun timeChoiceSetsTheFrameCountWithinLimits() {
        val six = NightPlanner.plan(NightPlan.Astro, 360, 1.63, 0.2, 6400)
        assertEquals(24, six.frames)
        val short = NightPlanner.plan(NightPlan.Astro, 30, 1.63, 0.2, 6400)
        assertEquals(NightPlanner.MIN_FRAMES, short.frames)
    }

    @Test fun labels() {
        assertEquals("15\"", NightPlanner.shutterLabel(15.0))
        assertEquals("1/4", NightPlanner.shutterLabel(0.25))
        assertEquals("4:00", NightPlanner.durationLabel(240.0))
    }

    @Test fun readoutLabelsParse() {
        assertEquals(1.0 / 30, NightPlanner.parseShutterLabel("1/30")!!, 1e-9)
        assertEquals(1.0 / 33000, NightPlanner.parseShutterLabel("1/33k")!!, 1e-12)
        assertEquals(0.8, NightPlanner.parseShutterLabel("0.8s")!!, 1e-9)
        assertEquals(15.0, NightPlanner.parseShutterLabel("15s")!!, 1e-9)
        assertEquals(null, NightPlanner.parseShutterLabel("180°"))
    }

    @Test fun shortTotalsReadInSeconds() {
        assertEquals("1.7 s", NightPlanner.durationLabel(1.7))
    }

    @Test fun aLensCappedAtOneSecondKeepsTheFramesWithinIt() {
        // Rawr 17U fork: the 17U's 1x advertises 1 s; 1/16 s at ISO 12750 (~800 at 1 s) plus NIGHT's 0.85 EV.
        val shot = NightPlanner.plan(NightPlan.LowLight, 30, 1.67, 0.0607, 12750, maxShutterS = 1.0)
        assertTrue(shot.frameShutterS <= 1.0)
        assertTrue(shot.iso in 1000..1600)
        val astro = NightPlanner.plan(NightPlan.Astro, 60, 1.67, 0.2, 6400, maxShutterS = 1.0)
        assertTrue(astro.frameShutterS <= 1.0)
        assertTrue(astro.iso <= 6400)
    }

    @Test fun brightenFollowsTheSceneAndTheMeterLimit() {
        assertEquals(0.0, NightPlanner.brightenEv(8.0, false), 1e-9)  // day: nothing added
        assertEquals(0.85, NightPlanner.brightenEv(-1.0, false), 1e-9)  // night: half of -1.7 back
        assertEquals(2.85, NightPlanner.brightenEv(-1.0, true), 1e-9)  // the meter at its limit: +2 EV
    }

    // Rawr 17U fork: LONG (Smooth / Light trails, from apos-fandango's rawr-xiaomi14u).
    @Test fun daylightSmoothIsHandheldViewfinderFrames() {
        val shot = NightPlanner.plan(NightPlan.Smooth, 5, 1.67, 1.0 / 1000, 50)
        assertEquals(NightPlan.Smooth, shot.plan)
        assertTrue(shot.handheld)
        assertTrue(shot.frameShutterS <= NightPlanner.VIEWFINDER_MAX_S)
        assertEquals(NightPlanner.MAX_FRAMES, shot.frames)
        assertEquals(1.0, shot.totalS, 0.01)  // 30 frames, one per 1/30 s
    }

    @Test fun daylightTrailsAreTooBright() {
        assertTrue(NightPlanner.plan(NightPlan.Trails, 20, 1.67, 1.0 / 1000, 50).tooBright)
    }

    @Test fun nightSmoothSpreadsTheExposureOverTripodFrames() {
        // 1/5 s at ISO 800: 3.2 s at ISO 50; 5 s in at least 4 frames caps the frame at 1 s.
        val shot = NightPlanner.plan(NightPlan.Smooth, 5, 1.67, 0.2, 800)
        assertEquals(1.0, shot.frameShutterS, 0.0)
        assertEquals(160, shot.iso)
        assertEquals(5, shot.frames)
        assertTrue(!shot.handheld && !shot.tooBright)
    }

    @Test fun longFramesStayWithinTheLensShutterLimit() {
        val shot = NightPlanner.plan(NightPlan.Trails, 60, 1.67, 0.2, 3200, maxShutterS = 1.0)
        assertEquals(1.0, shot.frameShutterS, 0.0)
        assertEquals(NightPlanner.MAX_FRAMES, shot.frames)
    }

    @Test
    fun starTrailsTakesTenSecondFramesForItsTime() {
        // A dark sky (the meter at 1/4 s, ISO 6400): 10 s frames at ISO 800, 20 min = 120 frames.
        val shot = NightPlanner.plan(NightPlan.StarTrails, 1200, 1.67, 0.25, 6400)
        assertEquals(NightPlan.StarTrails, shot.plan)
        assertEquals(10.0, shot.frameShutterS, 1e-9)
        assertEquals(800, shot.iso)
        assertEquals(120, shot.frames)
        assertEquals(false, shot.tooBright)
        // Until stopped: no frame count.
        assertEquals(0, NightPlanner.plan(NightPlan.StarTrails, 0, 1.67, 0.25, 6400).frames)
        assertEquals("∞ × 10\"", NightPlanner.shotLabel(NightPlanner.plan(NightPlan.StarTrails, 0, 1.67, 0.25, 6400)))
    }

    @Test
    fun starTrailsKeepsWithinTheLensAndRefusesDaylight() {
        // A lens that takes 1 s at most: 1 s frames, the ISO making up the rest (up to 3200).
        val short = NightPlanner.plan(NightPlan.StarTrails, 600, 1.67, 0.25, 6400, maxShutterS = 1.0)
        assertEquals(1.0, short.frameShutterS, 1e-9)
        assertEquals(3200, short.iso)
        assertEquals(600, short.frames)
        // Daylight (1/1000 s at ISO 50): too bright for a 10 s frame.
        assertEquals(true, NightPlanner.plan(NightPlan.StarTrails, 600, 1.67, 0.001, 50).tooBright)
        // vstar1 (Dec 18): a dark room metered at 1/17 s ISO 3188 takes ISO 800, not 125.
        assertEquals(800, NightPlanner.plan(NightPlan.StarTrails, 0, 1.67, 1.0 / 17, 3188).iso)
    }

    @Test fun starTrailsProbeLowersIsoForABrightSky() {
        val shot = NightShot(NightPlan.StarTrails, 10.0, 800, 60)
        // A dark sky (1.4% of clip at 10 s ISO 800): the plan stays.
        val dark = NightPlanner.trailsForProbe(shot, 10.0, 800.0, kotlin.math.log2(0.014))
        assertEquals(shot, dark.first)
        // A city sky (Dec 19): 3% of clip at the viewfinder's 1/16 s ISO 7394 is ~53% at 10 s ISO 800.
        val (city, level) = NightPlanner.trailsForProbe(shot, 0.0607, 7394.0, kotlin.math.log2(0.03))
        assertEquals(50, city.iso)  // ISO 50 allowed: the 10 s frames stay
        assertEquals(10.0, city.frameShutterS, 1e-9)
        assertEquals(60, city.frames)
        // Brighter still: ISO 50, then shorter frames for the same 10 min of exposure.
        val (glow, _) = NightPlanner.trailsForProbe(shot, 0.0607, 7394.0, kotlin.math.log2(0.06))
        assertEquals(50, glow.iso)
        assertEquals(6.0, glow.frameShutterS, 1e-9)
        assertEquals(100, glow.frames)
        assertTrue(level <= NightPlanner.STAR_TRAILS_SKY_TARGET)
        assertEquals(false, city.tooBright)
        // Less over: the ISO comes down, the 10 s frame stays.
        val (twilight, _) = NightPlanner.trailsForProbe(shot, 10.0, 800.0, kotlin.math.log2(0.2))
        assertEquals(10.0, twilight.frameShutterS, 1e-9)
        assertEquals(50, twilight.iso)
        // Paulo's beach under a full moon (Dec 25): 4.1% at ISO 160 was too light, 1.3% at ISO 50 right.
        val (moon, moonLevel) = NightPlanner.trailsForProbe(shot, 1.0 / 15, 797.0, -9.51)
        assertEquals(50, moon.iso)
        assertEquals(10.0, moon.frameShutterS, 1e-9)
        assertEquals(60, moon.frames)
        assertEquals(0.0129, moonLevel, 0.0003)
        // No reading: the plan stays.
        assertEquals(shot, NightPlanner.trailsForProbe(shot, 0.0, 0.0, Double.NaN).first)
        // The run's real length: 60 x 10 s took 11.8 min.
        assertEquals(708.0, NightPlanner.trailsWallS(shot), 1e-6)
    }

    @Test fun astroProbeLowersIsoUnderTheMoon() {
        // Paulo's beach (Dec 24, near full moon): 16 x 15 s at ISO 800, the viewfinder at 1/15 s ISO 797, key -8.72 EV.
        val plan = NightPlanner.plan(NightPlan.Astro, 0, 1.67, 1.0 / 15, 797, maxShutterS = 30.0, meterAtLimit = true)
        assertEquals(800, plan.iso)
        val (moon, level) = NightPlanner.trailsForProbe(plan, 1.0 / 15, 797.0, -8.72)
        assertEquals(NightPlan.Astro, moon.plan)
        assertEquals(15.0, moon.frameShutterS, 0.0)
        assertEquals(64, moon.iso)
        assertEquals(16, moon.frames)
        assertTrue(level <= NightPlanner.STAR_TRAILS_SKY_TARGET)
        // Much brighter: shorter frames, never more than the burst takes, never refused.
        val glow = NightPlanner.trailsForProbe(plan, 1.0 / 15, 797.0, -5.0).first
        assertEquals(50, glow.iso)
        assertEquals(NightPlanner.MAX_FRAMES, glow.frames)
        assertEquals(false, glow.tooBright)
        // A dark sky keeps the plan.
        assertEquals(plan, NightPlanner.trailsForProbe(plan, 1.0 / 15, 797.0, -13.0).first)
    }

    @Test fun anIsoSetByHandIsTheFramesIso() {
        val astro = NightPlanner.plan(NightPlan.Astro, 0, 1.67, 1.0 / 15, 50, maxShutterS = 30.0, handIso = 50)
        assertEquals(50, astro.iso)
        assertEquals(15.0, astro.frameShutterS, 0.0)
        val trails = NightPlanner.plan(NightPlan.StarTrails, 1200, 1.67, 1.0 / 15, 50, maxShutterS = 30.0, handIso = 50)
        assertEquals(50, trails.iso)
        assertEquals(120, trails.frames)
        assertEquals(false, trails.tooBright)
    }
}
