package com.rawr.camera.ui

import org.junit.Assert.assertEquals
import org.junit.Test

/** Rawr 17U fork: PEAKING and SCOPE are only in the VIEW sheet, DG in the lens filter; pins saved with them lose them and keep the rest. */
class DockGoneKeysTest {
    @Test
    fun savedPinsLosePeakingAndScope() {
        assertEquals(setOf("format", "film"), DockLayout.withoutGoneKeys(setOf("format", "peaking", "film", "scope", "dg")))
        assertEquals(emptySet<String>(), DockLayout.withoutGoneKeys(setOf("peaking")))
    }
}
