package com.rawr.camera.storage

import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.SimpleTimeZone

internal object CaptureFileNames {
    /**
     * Rawr 17U fork (from apos-fandango's rawr-xiaomi14u, Pano): the next still's name tag ("_PANO223105_03"), set
     * just before a pano frame's shutter and taken by that capture only (stale after 20 s), so no later photo picks
     * it up. Also the BRACKET sets' "_BKT<time>_02".
     */
    private val pendingSuffix = java.util.concurrent.atomic.AtomicReference<Pair<String, Long>?>(null)

    fun setNextStillSuffix(suffix: String) {
        pendingSuffix.set(if (suffix.isEmpty()) null else suffix to System.nanoTime())
    }

    fun takeStillSuffix(): String {
        val p = pendingSuffix.getAndSet(null) ?: return ""
        return if (System.nanoTime() - p.second < 20_000_000_000L) p.first else ""
    }

    /**
     * NIGHT STAR TRAILS: the run's frames go to their own folder (Documents/Rawr Night/TRAILS_<date>, out of the
     * galleries), not among the photos; null for every other still. Set and cleared by the run.
     */
    @Volatile var stillFolder: String? = null

    fun baseName(wallClockMillis: Long): String =
        "RAWR_" + SimpleDateFormat("yyyyMMdd_HHmmss_SSS", Locale.US).format(Date(wallClockMillis))

    fun baseName(captureTime: CaptureTime): String =
        "RAWR_" + SimpleDateFormat("yyyyMMdd_HHmmss_SSS", Locale.US).apply {
            timeZone = SimpleTimeZone(captureTime.utcOffsetMinutes * 60_000, "CaptureTime")
        }.format(Date(captureTime.wallClockUnixMillis))
}
