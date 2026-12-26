package com.rawr.camera.ui

import org.junit.Assert.assertEquals
import org.junit.Test

class DockMeterPlaceTest {
    @Test
    fun meterGoesBetweenFlashAndFilmInASavedRow() {
        assertEquals(
            listOf("format", "timer", "drive", "flash", "meter", "film", "multif", "mem"),
            DockLayout.meterBeforeFilm(listOf("format", "timer", "drive", "flash", "film", "multif", "meter", "mem"))
        )
        assertEquals(listOf("flash", "meter", "mem"), DockLayout.meterBeforeFilm(listOf("flash", "mem")))
        assertEquals(listOf("format", "mem"), DockLayout.meterBeforeFilm(listOf("format", "mem")))
    }
}
