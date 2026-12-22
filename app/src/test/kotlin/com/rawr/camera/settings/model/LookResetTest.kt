package com.rawr.camera.settings.model

import kotlin.test.*

class LookResetTest {
    @Test fun resetTabRestoresOnlyThatTab() {
        val look = LookSettings(tonemap = LookTonemap.Sigmoid, sigmoidContrast = 2f, chroma = 10f, dehazeOn = true)
            .with(LookControl.CbContrast, 20f).with(LookControl.SigmoidWhite, 200f)
        val colour = look.resetTab(LookTab.Colour)
        assertEquals(0f, colour.chroma)
        assertEquals(0f, colour[LookControl.CbContrast])
        assertEquals(200f, colour[LookControl.SigmoidWhite])
        val tone = look.resetTab(LookTab.Tonemap)
        assertEquals(1.5f, tone.sigmoidContrast)
        assertEquals(100f, tone[LookControl.SigmoidWhite])
        assertEquals(20f, tone[LookControl.CbContrast])
        assertEquals(LookTonemap.Sigmoid, tone.tonemap)
        assertFalse(LookSettings().isTabChanged(LookTab.Spatial))
        assertTrue(look.isTabChanged(LookTab.Spatial))
    }

    @Test fun baseCurveRoundTripsAndNeutralIsEmpty() {
        val pts = listOf(CurvePoint(0f, 0f), CurvePoint(0.5f, 0.6f), CurvePoint(1f, 1f))
        val look = LookSettings(tonemap = LookTonemap.CustomCurve).withBaseCurve(pts)
        assertEquals(pts, look.baseCurve)
        val c = look.toControls()
        assertEquals(3f, c[12]); assertEquals(0.5f, c[15]); assertEquals(0.6f, c[16])
        assertEquals(look.baseCurve, LookSettings.fromJson(look.toJson()).baseCurve)
        assertTrue(look.withBaseCurve(LookSettings.BASE_CURVE_NEUTRAL).baseCurve.isEmpty())
        assertTrue(LookSettings.tidyBaseCurve(listOf(CurvePoint(0.5f, 0.5f))).isEmpty())
    }
}
