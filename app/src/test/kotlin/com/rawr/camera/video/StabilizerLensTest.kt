package com.rawr.camera.video

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class StabilizerLensTest {
    @Test
    fun onlyTheXiaomi15TeleOpenedDirectlyKeepsItsOis() {
        assertTrue(StabilizerSensor.oisIgnoresOff("dada", "4", ""))
        assertFalse(StabilizerSensor.oisIgnoresOff("dada", "0", "4"))
        assertFalse(StabilizerSensor.oisIgnoresOff("dada", "2", ""))
        assertFalse(StabilizerSensor.oisIgnoresOff("nezha", "4", ""))
    }
}
