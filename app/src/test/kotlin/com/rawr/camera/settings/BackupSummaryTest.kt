package com.rawr.camera.settings

import com.rawr.camera.settings.preferences.BackupInfo
import com.rawr.camera.settings.preferences.BackupSection
import com.rawr.camera.settings.preferences.RestoreReport
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertTrue

class BackupSummaryTest {
    private fun info(
        sameModel: Boolean = true,
        model: String? = "V2562",
        appBuildType: String? = "debug",
        lenses: Int? = 3,
        luts: Int? = null
    ) = BackupInfo(
        2, "debug-f752c38d", appBuildType, "vivo", model, "17", 1797503334882L, sameModel, lenses, luts
    )

    private fun lines(info: BackupInfo) = backupSummary(info, { it }) { "17 Dec 2026" }

    @Test fun aBackupFromThisPhoneSaysSo() {
        assertEquals(
            listOf(
                "Made on vivo V2562", "Same model as this phone", "Android 17",
                "Rawr debug-f752c38d (debug)", "17 Dec 2026", "Lens profiles: 3"
            ),
            lines(info())
        )
    }

    @Test fun aBackupFromAnotherPhoneWarnsWhatStartsUnticked() {
        val shown = lines(info(sameModel = false, luts = 1))
        assertEquals("Made on vivo V2562", shown.first())
        assertFalse("Same model as this phone" in shown)
        assertTrue("Lens profiles: 3" in shown && "LUT profiles: 1" in shown)
        assertTrue(shown.last().startsWith("From another phone"))
        for (section in phoneTunedSections) assertFalse(restoreDefault(section, info(sameModel = false)), "$section")
        assertTrue(restoreDefault(BackupSection.Interface, info(sameModel = false)))
        assertTrue(restoreDefault(BackupSection.Image, info(sameModel = false)))
        // LUT profiles stay opt-in on any phone.
        assertFalse(restoreDefault(BackupSection.Luts, info()))
    }

    @Test fun everythingTicksOnTheSamePhone() {
        BackupSection.entries.filter { it.defaultOn }.forEach { assertTrue(restoreDefault(it, info()), "$it") }
    }

    @Test fun aBackupThatSaysLittleStillReads() {
        val bare = BackupInfo(1, null, null, null, null, null, null, true, null, null)
        assertEquals(listOf("Made on Unknown phone"), lines(bare))
        // A release build does not repeat its type.
        assertTrue("Rawr debug-f752c38d" in lines(info(appBuildType = "release")))
    }

    @Test fun theMessageAfterAnAddSaysWhatEachLibraryGot() {
        val report = RestoreReport(
            mapOf(BackupSection.Looks to 2, BackupSection.Luts to 0),
            mapOf(BackupSection.Looks to 1, BackupSection.Luts to 0)
        )
        assertEquals(
            "Backup restored\nSaved looks: added 2, skipped 1 (you already have them)\nLUT profiles: added 0",
            restoreMessage(report, { it })
        )
        // A plain restore has nothing to report beyond the fact.
        assertEquals("Backup restored", restoreMessage(RestoreReport(emptyMap(), emptyMap()), { it }))
    }

    @Test fun savedLooksFromAnotherPhoneStartTicked() {
        assertTrue(restoreDefault(BackupSection.Looks, info(sameModel = false)))
    }
}
