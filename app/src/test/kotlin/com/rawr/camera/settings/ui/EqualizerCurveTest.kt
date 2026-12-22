package com.rawr.camera.settings.ui

import kotlin.math.abs
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertTrue

class EqualizerCurveTest {
    private val values = doubleArrayOf(40.0, -30.0, 0.0, 55.0, -60.0, 10.0, 0.0, -20.0)

    @Test
    fun theCurvePassesThroughEveryNode() {
        for (kind in 0..2) for (placement in listOf(0.0, 12.0, -23.0)) {
            val v = if (kind == 0) DoubleArray(8) { values[it] * 2 } else values
            val curve = EqualizerCurve.sample(kind, v, placement, 1.0)
            val angles = EqualizerCurve.nodeAngles(placement)
            for (k in 0 until 8) {
                // The curve is sampled at whole degrees: read the two samples around the node and blend.
                val pos = angles[k] + 180.0
                val i = pos.toInt().coerceIn(0, 359); val j = (i + 1) % 360; val f = pos - i
                val at = curve[i] * (1 - f) + curve[j] * f
                assertEquals(v[k], at, 1.5, "kind $kind placement $placement node $k")
            }
        }
    }

    @Test
    fun neutralNodesGiveAFlatLine() {
        for (kind in 0..2) assertTrue(EqualizerCurve.sample(kind, DoubleArray(8), 0.0, 1.0).all { abs(it) < 1e-9 })
    }

    @Test
    fun nodesAreFortyFiveDegreesApartFromTwentyAndWrap() {
        val a = EqualizerCurve.nodeAngles(0.0)
        assertEquals(20.0, a[0], 1e-9)
        assertEquals(65.0, a[1], 1e-9)
        assertEquals(-115.0, a[5], 1e-9)
    }
}
