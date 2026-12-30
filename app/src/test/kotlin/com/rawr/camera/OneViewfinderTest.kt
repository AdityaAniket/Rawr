package com.rawr.camera

import android.app.Activity
import org.junit.After
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner

@RunWith(RobolectricTestRunner::class)
@org.robolectric.annotation.Config(sdk = [34])
class OneViewfinderTest {
    private fun screen() = Robolectric.buildActivity(Activity::class.java).create()

    @After fun off() = OneViewfinder.clear()

    @Test fun aSecondOneClosesAndTheFirstStays() {
        val first = screen()
        assertFalse(OneViewfinder.closeIfSecond(first.get(), restored = false))
        val second = screen()
        assertTrue(OneViewfinder.closeIfSecond(second.get(), restored = false))
        assertTrue(second.get().isFinishing)
        assertFalse(first.get().isFinishing)
    }

    @Test fun aClosedOrClosingOneDoesNotCount() {
        val first = screen()
        OneViewfinder.closeIfSecond(first.get(), restored = false)
        first.get().finish()
        val second = screen()
        assertFalse(OneViewfinder.closeIfSecond(second.get(), restored = false))
        second.destroy()
        assertFalse(OneViewfinder.closeIfSecond(screen().get(), restored = false))
    }

    @Test fun oneAndroidRestoresIsKept() {
        OneViewfinder.closeIfSecond(screen().get(), restored = false)
        val restored = screen()
        assertFalse(OneViewfinder.closeIfSecond(restored.get(), restored = true))
        assertFalse(restored.get().isFinishing)
    }
}
