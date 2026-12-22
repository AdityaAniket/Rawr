package com.rawr.camera.rextone

import kotlin.test.*

class ReferenceCacheTest {
    private val essentials = listOf("input.dng", "thumb.jpg", "scene_hist.txt", "job.json", "input.dng.raw16-v1")
    private val demosaic = "input.dng.linear-lsc-bl127.5-bl127.5-bl127.6-bl127.6-1.8-1.0-1.5.Amaze-auto20.000000-balanced-v2"
    private val proxy = "input.dng.linear-lsc-bl127.5-bl127.5-bl127.6-bl127.6.proxy"

    @Test fun theDemosaicIsKeptOnlyForPicturesInTheKeepSet() {
        val names = essentials + listOf(demosaic, "$demosaic-fd2s-v1", "$demosaic-fd2s-v1.rendered", proxy)
        assertEquals(emptySet(), referenceCacheVictims(names, keepDemosaic = true))
        assertEquals(setOf(demosaic, "$demosaic-fd2s-v1", "$demosaic-fd2s-v1.rendered"), referenceCacheVictims(names, keepDemosaic = false))
    }

    @Test fun cachesUnderTheOldBlackLevelNamesGoOnceCorrectedOnesExist() {
        val old = listOf("input.dng.linear-lsc-1.8-1.0-1.5.Amaze-auto20.000000-balanced-v2", "input.dng.linear-lsc.proxy",
            "input.dng.linear-lsc.proxy-45-17-1998-1331-1280x853")
        assertEquals(old.toSet(), referenceCacheVictims(essentials + old + proxy, keepDemosaic = true))
        // Without corrected caches the plain names are the only ones (a whole-number black level) and stay.
        assertEquals(emptySet(), referenceCacheVictims(essentials + old, keepDemosaic = true))
    }

    @Test fun theDngItsThumbnailAndFilesBeingWrittenAreNeverListed() {
        val names = essentials + listOf("$demosaic.tmp", "input.dng.linear-lsc-1.8-1.0-1.5.Amaze-x.tmp", "other.bin")
        assertEquals(emptySet(), referenceCacheVictims(names + proxy, keepDemosaic = false).intersect((essentials + "other.bin").toSet()))
        assertTrue("$demosaic.tmp" !in referenceCacheVictims(names, keepDemosaic = false))
    }
}
