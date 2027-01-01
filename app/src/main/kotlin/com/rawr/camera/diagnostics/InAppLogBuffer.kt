package com.rawr.camera.diagnostics

import android.content.Context
import android.os.Build
import android.os.Process
import android.util.Log
import java.io.File
import java.io.PrintWriter
import java.io.StringWriter
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * Lightweight in-app ring log buffer for devices (e.g. Honor OS / MagicOS) that block or strip
 * the app's own `logcat` subprocess output. Keeps the latest [MAX_ENTRIES] entries in memory with
 * bounded overhead, captures uncaught crashes, and flushes cleanly to `files/rawr_in_app_log.txt`
 * for inclusion in diagnostic bundles.
 */
object InAppLogBuffer {
    const val FILE = "rawr_in_app_log.txt"
    private const val MAX_ENTRIES = 4096

    private val lock = Any()
    private val ring = arrayOfNulls<String>(MAX_ENTRIES)
    private var head = 0
    private var size = 0
    private var totalWritten = 0L
    private var installedCrashHandler = false
    private var appFilesDir: File? = null

    private val timeFormat = object : ThreadLocal<SimpleDateFormat>() {
        override fun initialValue(): SimpleDateFormat =
            SimpleDateFormat("yyyy-MM-dd HH:mm:ss.SSS", Locale.US)
    }

    fun install(context: Context) {
        synchronized(lock) {
            appFilesDir = context.applicationContext.filesDir
            if (!installedCrashHandler) {
                installedCrashHandler = true
                val previous = Thread.getDefaultUncaughtExceptionHandler()
                Thread.setDefaultUncaughtExceptionHandler { thread, throwable ->
                    runCatching {
                        e("RawrCrash", "UNCAUGHT on thread=${thread.name}", throwable)
                        flushToFile()
                    }
                    previous?.uncaughtException(thread, throwable)
                }
            }
        }
        i(
            "InAppLogBuffer",
            "installed pid=${Process.myPid()} device=${Build.MANUFACTURER} ${Build.MODEL} " +
                "android=${Build.VERSION.RELEASE} sdk=${Build.VERSION.SDK_INT}"
        )
    }

    fun d(tag: String, message: String) = record('D', tag, message, null)
    fun i(tag: String, message: String) = record('I', tag, message, null)
    fun w(tag: String, message: String, tr: Throwable? = null) = record('W', tag, message, tr)
    fun e(tag: String, message: String, tr: Throwable? = null) = record('E', tag, message, tr)

    fun record(level: Char, tag: String, message: String, tr: Throwable? = null) {
        val stamp = timeFormat.get()?.format(Date()).orEmpty()
        val threadName = Thread.currentThread().name
        val base = "$stamp $level/$tag [$threadName]: $message"
        val line = if (tr == null) {
            base
        } else {
            val sw = StringWriter(512)
            tr.printStackTrace(PrintWriter(sw))
            "$base\n$sw".trimEnd()
        }
        synchronized(lock) {
            ring[head] = line
            head = (head + 1) % MAX_ENTRIES
            if (size < MAX_ENTRIES) size++
            totalWritten++
        }
    }

    fun snapshotText(): String {
        val lines: ArrayList<String>
        val dropped: Long
        synchronized(lock) {
            lines = ArrayList(size)
            val start = (head - size + MAX_ENTRIES) % MAX_ENTRIES
            for (idx in 0 until size) {
                ring[(start + idx) % MAX_ENTRIES]?.let { lines.add(it) }
            }
            dropped = (totalWritten - size).coerceAtLeast(0L)
        }
        return buildString(lines.size * 96 + 256) {
            appendLine("RAWR IN-APP LOG BUFFER v1")
            appendLine(
                "pid=${Process.myPid()} retained=${lines.size} capacity=$MAX_ENTRIES dropped=$dropped " +
                    "device=${Build.MANUFACTURER} ${Build.MODEL} android=${Build.VERSION.RELEASE}"
            )
            for (line in lines) appendLine(line)
        }
    }

    fun flushToFile(context: Context? = null): File? {
        val dir = context?.filesDir ?: synchronized(lock) { appFilesDir } ?: return null
        return runCatching {
            val outFile = File(dir, FILE)
            val tmpFile = File(dir, "$FILE.tmp")
            tmpFile.writeText(snapshotText())
            if (!tmpFile.renameTo(outFile)) {
                outFile.writeText(tmpFile.readText())
                tmpFile.delete()
            }
            outFile
        }.onFailure {
            Log.w("InAppLogBuffer", "Failed to flush in-app log buffer", it)
        }.getOrNull()
    }
}
