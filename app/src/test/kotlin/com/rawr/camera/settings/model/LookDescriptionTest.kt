package com.rawr.camera.settings.model

import org.junit.Assert.assertTrue
import org.junit.Assert.assertFalse
import org.junit.Test

class LookDescriptionTest {
    private val noLuts = { _: String -> null as String? }

    @Test fun defaultLookNamesTheStagesAndOmitsDefaults() {
        val text = LookDescription.full(LookSettings(), noLuts)
        assertTrue(text, text.contains("Tonemap: RAWR NTRL"))
        assertTrue(text, text.contains("Local tone: automatic"))
        assertTrue(text, text.contains("Dehaze: off"))
        assertTrue(text, text.contains("Colour balance rgb: default"))
        assertTrue(text, text.contains("Grading curves: none"))
        assertTrue(text, text.contains("Look LUT: none"))
    }

    @Test fun changedValuesAreListedWithTheirTonemap() {
        val look = LookSettings(tonemap = LookTonemap.Filmic, filmicWhite = 6f, saturation = 12f, dehazeOn = true)
            .with(LookControl.FilmicBalance, 20f).with(LookControl.EqHueRed, 15f)
        val text = LookDescription.full(look, noLuts)
        assertTrue(text, text.contains("Tonemap: filmic rgb (white 6.00 EV"))
        assertTrue(text, text.contains("- Balance: 20.00"))
        assertTrue(text, text.contains("- Saturation: +12.0 %"))
        assertTrue(text, text.contains("- Hue red: 15.00"))
        assertTrue(text, text.contains("Dehaze: strength 20 %"))
    }

    @Test fun lutIsNamedAndFilmKeepsOnlyTheStagesBeforeIt() {
        val look = LookSettings(lookLutId = "a")
        assertTrue(LookDescription.full(look) { if (it == "a") "Teal" else null }.contains("Look LUT: Teal, strength 100 %"))
        val stage = LookDescription.stage(look)
        assertTrue(stage.contains("Local tone"))
        assertFalse(stage.contains("Tonemap"))
    }
}
