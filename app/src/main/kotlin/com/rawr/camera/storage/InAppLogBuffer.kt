package com.rawr.camera.storage

import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * Lightweight bounded ring buffer for Kotlin-side diagnostic logs in standard `logcat -v threadtime`
 * format. Used as a fallback/supplement when the device OEM (e.g. Honor MagicOS) mutes `logcat -d`.
 */
internal object InAppLogBuffer {
    private const val MAX_LINES = 1500
    private val lock = Any()
    private val lines = ArrayDeque<String>(MAX_LINES)
    private val dateFormat = object : ThreadLocal<SimpleDateFormat>() {
        override fun initialValue(): SimpleDateFormat =
            SimpleDateFormat("MM-dd HH:mm:ss.SSS", Locale.US)
    }

    fun record(level: Char, tag: String, message: String) {
        val stamp = dateFormat.get()?.format(Date()) ?: "01-01 00:00:00.000"
        val pid = android.os.Process.myPid()
        val tid = android.os.Process.myTid()
        val clean = message.trimEnd('\r', '\n')
        val line = String.format(Locale.US, "%s %5d %5d %c %s: %s", stamp, pid, tid, level, tag, clean)
        synchronized(lock) {
            if (lines.size >= MAX_LINES) lines.removeFirst()
            lines.addLast(line)
        }
    }

    fun snapshot(): String = synchronized(lock) {
        if (lines.isEmpty()) "" else lines.joinToString("\n", postfix = "\n")
    }
}
