package com.rawr.camera.ui

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class ZoomDialLabelsTest {
    @Test
    fun theEndWinsOverTheRoundValueBesideIt() {
        val written = labelsThatFit(listOf(0.6, 1.0, 2.0, 5.0, 10.0, 20.0, 50.0, 100.0, 120.0, 3.205), listOf(0.6, 1.0, 3.205))
        assertTrue(120.0 in written && 50.0 in written)
        assertFalse(100.0 in written)
        assertEquals(9, written.size)
    }
}
