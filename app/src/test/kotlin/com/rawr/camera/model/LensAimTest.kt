package com.rawr.camera.model

import org.junit.Test
import kotlin.math.abs
import kotlin.test.assertEquals
import kotlin.test.assertTrue

class LensAimTest {
    @Test
    fun `taps and boxes go through the same window both ways`() {
        for (zoom in listOf(1f, 2f, 2.6f, 3.2f, 6f)) {
            val aim = LensAim.of("2", zoom, follows = true)
            val p = NormalizedPoint(.3f, .8f)
            val back = aim.toScreen(aim.toFrame(p))
            assertTrue(abs(back.x - p.x) < 1e-4f && abs(back.y - p.y) < 1e-4f)
            // The window stays inside the picture.
            for (corner in listOf(NormalizedPoint(0f, 0f), NormalizedPoint(1f, 1f))) {
                val f = aim.toFrame(corner)
                assertTrue(f.x in 0f..1f && f.y in 0f..1f)
            }
        }
    }

    @Test
    fun `only the 1x beyond 2x in video that follows the zoom moves`() {
        val at = LensAim.of("2", 75f / 23.4f, follows = true)
        assertEquals(3.13f, at.zoom, 1e-3f)
        assertTrue(at.x < 0f && at.y < 0f)  // the tele looks to the upright picture's left and up
        for (still in listOf(LensAim.of("2", 3f, false), LensAim.of("4", 3f, true), LensAim.of("2", 2f, true)))
            assertTrue(still.x == 0f && still.y == 0f && (still.zoom == 3f || still.zoom == 2f))
    }
}
