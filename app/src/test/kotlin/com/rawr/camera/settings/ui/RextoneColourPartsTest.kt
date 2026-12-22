package com.rawr.camera.settings.ui

import com.rawr.camera.settings.model.LookControl
import com.rawr.camera.settings.model.LookSettings
import kotlin.test.*

class RextoneColourPartsTest {
    private val shadowsTint = LookSettings().with(LookControl.CbShadowsHue, 200f).with(LookControl.CbShadowsChroma, 5f)

    @Test fun aWayIsMarkedUnderFourWaysOnlyAndItsOwnRange() {
        assertTrue(RextoneColourParts.changed(shadowsTint, ColourPart.Ways))
        assertTrue(RextoneColourParts.changed(shadowsTint, ColourPart.Ways, 0))   // shadows
        assertFalse(RextoneColourParts.changed(shadowsTint, ColourPart.Ways, 2))  // highlights
        assertFalse(RextoneColourParts.changed(shadowsTint, ColourPart.Ranges))
        assertFalse(RextoneColourParts.changed(shadowsTint, ColourPart.Balance))
    }

    @Test fun masksAreNotWaysAndSaturationOfShadowsIsARange() {
        val look = LookSettings().with(LookControl.CbShadowsWeight, 150f).with(LookControl.CbSaturationShadows, 10f)
        assertFalse(RextoneColourParts.changed(look, ColourPart.Ways))
        assertTrue(RextoneColourParts.changed(look, ColourPart.Ranges, 3))
        assertTrue(RextoneColourParts.changed(look, ColourPart.Ranges, 1))
        assertFalse(RextoneColourParts.changed(look, ColourPart.Ranges, 0))
    }

    @Test fun equalizerViewsSplitByKind() {
        val look = LookSettings().with(LookControl.EqSatCyan, 20f)
        assertTrue(RextoneColourParts.changed(look, ColourPart.Equalizer, 1))
        assertFalse(RextoneColourParts.changed(look, ColourPart.Equalizer, 0))
        assertFalse(RextoneColourParts.changed(look, ColourPart.Equalizer, 2))
        assertTrue(RextoneColourParts.changed(LookSettings().with(LookControl.EqWhiteLevel, 2f), ColourPart.Equalizer, 3))
        assertFalse(RextoneColourParts.changed(LookSettings().with(LookControl.EqHueSmoothing, 1.5f), ColourPart.Equalizer, 0))
    }
}
