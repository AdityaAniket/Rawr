package com.rawr.camera.ui

import com.rawr.camera.settings.model.RawrMetering
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNotNull
import org.junit.Test

class KeyHelpChoiceTest {
    private fun help(tray: String, value: String, label: String = "", tag: String = ""): String? {
        val item = DockTray.Item(value, label, false, tag) {}
        return KeyHelp.choice(DockTray.Spec(tray, "", listOf(item)), item)
    }

    @Test
    fun everyMeteringExplainsItself() {
        RawrMetering.entries.forEach { assertEquals(it.help, help("meter", "", tag = "meter_${it.name}")) }
    }

    @Test
    fun theOtherTraysHaveATextForEachChoice() {
        com.rawr.camera.burst.BurstDrive.MODES.forEach { assertNotNull(it, help("drive", it, tag = "drive_$it")) }
        com.rawr.camera.video.VideoCodecSettings.Format.entries.forEach { assertNotNull(it.label, help("codec", it.label)) }
        listOf("video_res", "video_fps", "file_format", "format_photo", "timer_auto", "timer_auto_trigger", "dcp_1x").forEach {
            assertNotNull(it, help(it, "OFF"))
        }
    }

    @Test
    fun aVariantIsKnownByItsName() {
        val normal = KeyHelp.variant("1x NORMAL")
        assertNotEquals(normal, KeyHelp.variant("1x 50MP Q"))
        assertEquals(KeyHelp.variant("1x DCG"), KeyHelp.variant("23mm DCG4"))
        assertNotEquals(KeyHelp.variant("1x DCG"), KeyHelp.variant("1x ISZ"))
    }
}
