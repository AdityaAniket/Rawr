package com.rawr.camera.settings.preferences

import android.app.Activity
import android.content.Context
import android.content.Intent
import android.os.Handler
import android.os.Looper
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream

/**
 * Rawr 17U fork: the fork's own preferences in Ed's backup (#226). Ed's backup holds the app's one settings store;
 * what the fork adds keeps its choices in small preference files of their own (the dock's layout, MEM, the photo
 * frames, stabilisation, the grip, ...), which a backup did not carry. They travel with the Interface section, as
 * two extra entries under fork/ that a Rawr without them skips (its reader ignores entries it does not know).
 *
 * Only the files listed here go: what belongs to this phone or this moment (GPU driver, the gallery's last photo,
 * notices already seen, the Renderer's queues, the encoder's measurements, the last lens) stays out.
 */
object ForkBackup {
    const val DIR = "fork/"
    private const val PREFS_ENTRY = DIR + "prefs.json"
    private const val LOGO_ENTRY = DIR + "frame_logo.png"
    private const val STAGED_PREFS = "fork_prefs.json"
    private const val STAGED_LOGO = "fork_frame_logo.png"
    private const val LOGO_FILE = "frame_logo.png"

    /** Choices that mean the same on any phone. */
    private val anyPhone = listOf(
        "rawr_dock_layout", "rawr_mem_slots", "photo_frame", "rawr_video_codec", "rawr_front_pip", "rawr_grip",
        "rawr_camera_controls", "rawr_video_shutter", "rawr_theme", "rawr_tap_focus", "rawr_night",
        "rawr_landscape_layout", "rawr_flash", "rawr_burst", "rawr_gallery",
        "rawr_focus_rescue", "rawr_focal_exif"
    )

    /** Choices tied to this model's lenses and hardware: taken only from a backup of the same model. */
    private val thisModel = listOf(
        "rawr_lens_groups", "rawr_lens_double_tap", "rawr_lenses", "rawr_lofic", "rawr_digital_zoom", "rawr_17u",
        "rawr_leitz_ring"
    )

    /** True after [restore] wrote something: the app must start again to read it. */
    @Volatile var restored = false
        private set

    fun write(context: Context, zip: ZipOutputStream) {
        val all = JSONObject()
        for (name in anyPhone + thisModel) {
            val values = context.getSharedPreferences(name, Context.MODE_PRIVATE).all
            if (values.isEmpty()) continue
            val file = JSONObject()
            for ((key, value) in values) {
                val entry = JSONObject()
                when (value) {
                    is Boolean -> entry.put("type", "boolean").put("value", value)
                    is Int -> entry.put("type", "int").put("value", value)
                    is Long -> entry.put("type", "long").put("value", value)
                    is Float -> entry.put("type", "float").put("value", value.toDouble())
                    is String -> entry.put("type", "string").put("value", value)
                    is Set<*> -> entry.put("type", "strings").put("value", JSONArray(value.filterIsInstance<String>()))
                    else -> continue
                }
                file.put(key, entry)
            }
            all.put(name, file)
        }
        zip.putNextEntry(ZipEntry(PREFS_ENTRY))
        zip.write(all.toString(2).toByteArray())
        zip.closeEntry()
        val logo = File(context.filesDir, LOGO_FILE)
        if (logo.isFile) {
            zip.putNextEntry(ZipEntry(LOGO_ENTRY))
            logo.inputStream().use { it.copyTo(zip) }
            zip.closeEntry()
        }
    }

    /** Where a fork/ entry of a backup being read is kept until the restore; null for one this version does not know. */
    fun stagedFile(staging: File, entryName: String): File? = when (entryName) {
        PREFS_ENTRY -> File(staging, STAGED_PREFS)
        LOGO_ENTRY -> File(staging, STAGED_LOGO)
        else -> null
    }

    /** Writes the staged preferences back. Each file in the backup replaces the one on the phone. */
    fun restore(context: Context, staging: File, sameModel: Boolean) {
        val staged = File(staging, STAGED_PREFS)
        if (!staged.isFile) return
        val all = JSONObject(staged.readText())
        val allowed = if (sameModel) anyPhone + thisModel else anyPhone
        var wrote = false
        for (name in allowed) {
            val file = all.optJSONObject(name) ?: continue
            val editor = context.getSharedPreferences(name, Context.MODE_PRIVATE).edit().clear()
            for (key in file.keys()) {
                val entry = file.optJSONObject(key) ?: continue
                when (entry.optString("type")) {
                    "boolean" -> editor.putBoolean(key, entry.getBoolean("value"))
                    "int" -> editor.putInt(key, entry.getInt("value"))
                    "long" -> editor.putLong(key, entry.getLong("value"))
                    "float" -> editor.putFloat(key, entry.getDouble("value").toFloat())
                    "string" -> editor.putString(key, entry.getString("value"))
                    "strings" -> {
                        val array = entry.getJSONArray("value")
                        editor.putStringSet(key, (0 until array.length()).map { array.getString(it) }.toSet())
                    }
                }
            }
            // Written before returning: the app starts again right after.
            if (editor.commit()) wrote = true
        }
        val logo = File(staging, STAGED_LOGO)
        if (logo.isFile && logo.length() in 1..(4L shl 20)) {
            logo.copyTo(File(context.filesDir, LOGO_FILE), overwrite = true)
            wrote = true
        }
        if (wrote) restored = true
    }

    /**
     * Starts the app again, a moment after a restore: the fork's screens read their preferences when they open and
     * would otherwise go on with (and later save) what they held before.
     */
    fun restartAfterRestore(activity: Activity) {
        if (!restored) return
        restored = false
        Handler(Looper.getMainLooper()).postDelayed({
            // The camera by name: the package's "launch" activity can be the Renderer's own icon (first run on the
            // 17 Ultra reopened the Renderer).
            val launch = Intent(activity, com.rawr.camera.MainActivity::class.java)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK)
            activity.startActivity(launch)
            activity.finishAffinity()
            Runtime.getRuntime().exit(0)
        }, 1500L)
    }
}
