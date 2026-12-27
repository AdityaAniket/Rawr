package com.rawr.camera.frame

import org.junit.Assert.assertFalse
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
}
