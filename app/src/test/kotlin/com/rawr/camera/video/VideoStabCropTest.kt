package com.rawr.camera.video

import kotlin.test.Test
import kotlin.test.assertEquals
import org.json.JSONObject

/** Rawr 17U fork: Open Gate's stabilisation crop; the same rule as native videoStabCrop (VideoCrop.h). */
class VideoStabCropTest {
    private fun crop(w: Int, h: Int, n: Int) = VideoStabCrop.apply(VideoFrameSize(w, h), n).let { it.width to it.height }

    @Test
    fun cropKeepsSixtyFourthsInSteps() {
        assertEquals(3712 to 2784, crop(4096, 3072, VideoStabCrop.STANDARD))
        assertEquals(3328 to 2496, crop(4096, 3072, VideoStabCrop.STRONG))
        assertEquals(3088 to 2320, crop(3408, 2560, VideoStabCrop.STANDARD))  // above 30 fps
        assertEquals(4096 to 3072, crop(4096, 3072, 0))
        assertEquals(4096 to 3072, crop(4096, 3072, 64))
    }

    /** Under 1.25x (native kVideoMinResampleScale): never the Xiaomi 15's fractional reduction instead of the crop. */
    @Test
    fun cropsStayUnderTheFractionalReduction() {
        for (n in listOf(VideoStabCrop.STANDARD, VideoStabCrop.STRONG)) {
            for ((w, h) in listOf(4096 to 3072, 3408 to 2560, 8192 to 6144, 4080 to 3060)) {
                val c = VideoStabCrop.apply(VideoFrameSize(w, h), n)
                kotlin.test.assertTrue(minOf(w.toDouble() / c.width, h.toDouble() / c.height) < 1.25, "$n $w x $h")
            }
        }
    }

    @Test
    fun onlyOpenGateIsCropped() {
        val snapshot = JSONObject().put("rawWidth", 4096).put("rawHeight", 3072)
        val gate = VideoResolutionMode.OPEN_GATE.resolve(snapshot, stabCrop = VideoStabCrop.STANDARD)
        assertEquals(3712 to 2784, gate.width to gate.height)
        val uhd = VideoResolutionMode.UHD4K.resolve(snapshot, stabCrop = VideoStabCrop.STRONG)
        assertEquals(3840 to 2160, uhd.width to uhd.height)
        val plain = VideoResolutionMode.OPEN_GATE.resolve(snapshot)
        assertEquals(4096 to 3072, plain.width to plain.height)
    }
}
