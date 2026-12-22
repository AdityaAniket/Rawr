package com.rawr.camera.settings.model

import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertTrue

class CurveSplineTest {
    @Test
    fun identityCurveReturnsItsInputInsideAndOutside() {
        val s = CurveSpline(GradingCurves.IDENTITY)
        for (v in listOf(-9f, -8f, -2.5f, 0f, 3.3f, 6f, 7.5f)) assertEquals(v, s.eval(v), 1e-5f)
    }

    @Test
    fun curveGoesThroughItsPointsAndStaysMonotone() {
        val pts = listOf(CurvePoint(-8f, -8f), CurvePoint(-2f, -3f), CurvePoint(0f, 0.5f), CurvePoint(3f, 2f), CurvePoint(6f, 6f))
        val s = CurveSpline(pts)
        pts.forEach { assertEquals(it.y, s.eval(it.x), 1e-4f) }
        var last = s.eval(-8f)
        var v = -8f
        while (v <= 6f) { val y = s.eval(v); assertTrue(y >= last - 1e-5f); last = y; v += 0.05f }
    }
}

class CurveEndsTest {
    @Test fun anOldCurveStoppingShortIsExtendedOnItsEndTangent() {
        val t = GradingCurves.tidy(listOf(CurvePoint(-8f, -8f), CurvePoint(6f, 6f)))
        assertTrue(GradingCurves(l = t).isNeutral)
        assertEquals(CurvePoint(-10f, -10f), t.first())
        val lifted = GradingCurves.tidy(listOf(CurvePoint(-8f, -6f), CurvePoint(0f, 0f), CurvePoint(6f, 6f)))
        assertEquals(CurvePoint(-10f, -6f - 6f / 8f * 2f), lifted.first())
        assertEquals(CurvePoint(8f, 8f), lifted.last())
    }
}
