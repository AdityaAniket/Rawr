package com.rawr.camera.frame

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class PhotoFrameNamesTest {
    @Test
    fun aSetsShotsStayBareAndARextureBracketPhotoGetsItsFrame() {
        assertTrue(FrameNames.isMergeMaterial("RAWR_20261227_112159_255_BKT112159_02.jpg"))
        assertTrue(FrameNames.isMergeMaterial("RAWR_20261227_112159_255_BKT112159_02_MF6.jpg"))
        assertTrue(FrameNames.isMergeMaterial("RAWR_20261227_112159_255_PANO03.jpg"))
        assertFalse(FrameNames.isMergeMaterial("RAWR_20261227_112159_255_MF25_BKT5.jpg"))
        assertFalse(FrameNames.isMergeMaterial("RAWR_20261227_112214_637_MF25.jpg"))
    }

    @Test fun aPhotoOfManyExposuresSaysHowMany() {
        assertEquals("120x10s", FrameNames.shutterOfMany("Captured with Rawr\nStar trails: 120 frames x 10 s, 23.6 min\n\nPARAMETERS\n"))
        assertEquals("118x10s", FrameNames.shutterOfMany("Captured with Rawr\nStar trails: 118 of 120 frames x 10 s, 23.6 min\n"))
        assertEquals("4x15s", FrameNames.shutterOfMany("Multiframe parameters:\n- Frames: 4 x 15 s\n- Output: 4096x3072\n"))
        assertNull(FrameNames.shutterOfMany("Multiframe parameters:\n- Frames: 17\n- Output: 4096x3072\n"))
        assertNull(FrameNames.shutterOfMany("Captured with Rawr\nSingle frame\n"))
    }
}
