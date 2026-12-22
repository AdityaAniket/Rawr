package com.rawr.camera.settings.ui

import kotlin.math.abs
import kotlin.test.Test
import kotlin.test.assertTrue

class RextoneColourScaleTest {
    /** darktable's own route (Ych, CAT16 D65 to D50, D50 sRGB matrix), computed from its source; the app takes sRGB straight from D65. */
    private val reference = listOf(
        0 to floatArrayOf(1.0f, 0.4551f, 0.467f), 30 to floatArrayOf(1.0f, 0.5665f, 0.0f),
        60 to floatArrayOf(1.0f, 0.7626f, 0.0f), 90 to floatArrayOf(1.0f, 0.9953f, 0.0f),
        120 to floatArrayOf(0.4905f, 1.0f, 0.12f), 150 to floatArrayOf(0.0f, 1.0f, 0.7866f),
        180 to floatArrayOf(0.0f, 1.0f, 0.9944f), 210 to floatArrayOf(0.0f, 0.8648f, 1.0f),
        240 to floatArrayOf(0.0f, 0.7068f, 1.0f), 270 to floatArrayOf(0.4899f, 0.4992f, 1.0f),
        300 to floatArrayOf(0.9263f, 0.4586f, 1.0f), 330 to floatArrayOf(1.0f, 0.4101f, 0.7351f)
    )

    @Test fun hueRampMatchesDarktablesColours() {
        for ((deg, want) in reference) {
            val c = RextoneColourScale.ych(0.2, deg.toDouble())
            val got = floatArrayOf(c.red, c.green, c.blue)
            for (i in 0..2) assertTrue(abs(got[i] - want[i]) < 0.01f, "hue $deg channel $i: ${got[i]} vs ${want[i]}")
        }
    }
}
