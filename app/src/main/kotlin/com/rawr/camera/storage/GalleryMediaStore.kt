package com.rawr.camera.storage

import androidx.core.content.edit
import android.content.Context
import android.net.Uri
import android.provider.MediaStore

/** Read-only MediaStore access for the capture-screen "last image" affordance. */
class GalleryMediaStore(private val context: Context) {
    private val prefs = context.getSharedPreferences("gallery_thumbnail", Context.MODE_PRIVATE)

    fun rememberPublishedJpeg(uri: Uri) {
        prefs.edit { putString("latest_jpeg_uri", uri.toString()) }
    }

    /**
     * Newest Rawr capture: the remembered JPEG, else the newest RAWR_ JPEG or
     * DNG (a DNG-only capture still gets a thumbnail). A JPEG published with
     * the same name as the newest DNG is preferred; it decodes faster.
     */
    fun findLatestRawrImage(): Uri? {
        val collection = MediaStore.Images.Media.EXTERNAL_CONTENT_URI
        val projection = arrayOf(MediaStore.Images.Media._ID, MediaStore.Images.Media.DISPLAY_NAME)
        // Only where Rawr saves (DCIM/, Pictures/): a RAWR_ file copied elsewhere for a test (Paulo, Dec 13: a Dec 10
        // photo in /sdcard/hot9b) is no capture to show, and a gallery may not open it.
        val selection =
            "(${MediaStore.Images.Media.DISPLAY_NAME} LIKE ? OR ${MediaStore.Images.Media.DISPLAY_NAME} LIKE ? OR ${MediaStore.Images.Media.DISPLAY_NAME} LIKE ?) AND " +
                "${MediaStore.Images.Media.IS_PENDING} = 0 AND " +
                "(${MediaStore.Images.Media.RELATIVE_PATH} LIKE 'DCIM/%' OR ${MediaStore.Images.Media.RELATIVE_PATH} LIKE 'Pictures/%')"
        val selectionArgs = arrayOf("RAWR_%.png", "RAWR_%.jpg", "RAWR_%.dng")
        val sortOrder = "${MediaStore.Images.Media.DATE_ADDED} DESC, ${MediaStore.Images.Media._ID} DESC"
        // Rawr 17U fork (Paulo, Dec 13: the gallery button showed a photo whose viewer opened black): a row whose file
        // is gone (deleted outside MediaStore, e.g. over adb) stays listed; the newest row whose file still opens wins.
        val newest = context.contentResolver.query(collection, projection, selection, selectionArgs, sortOrder)?.use { cursor ->
            val all = buildList {
                while (size < 40 && cursor.moveToNext()) add(cursor.getLong(0) to cursor.getString(1).orEmpty())
            }
            val rows = all.filter { opens(Uri.withAppendedPath(collection, it.first.toString())) }.take(4)
            android.util.Log.i("RawrGallery", "GALLERY_QUERY rows=${all.size} first=${all.firstOrNull()?.second} kept=${rows.map { it.second }}")
            val first = rows.firstOrNull() ?: return@use null
            // The capture's JPEG when it has one: a merged shot's is "…_372_MF17.jpg" beside "…_372.dng".
            val base = first.second.substringBeforeLast('.').replace(Regex("_(MF|ASTRO)\\d+$"), "")
            (rows.firstOrNull { (it.second.endsWith(".png", true) || it.second.endsWith(".jpg", true)) && it.second.startsWith(base) } ?: first)
        } ?: return rememberedJpeg()
        android.util.Log.i("RawrGallery", "GALLERY_LATEST id=${newest.first} name=${newest.second}")
        return Uri.withAppendedPath(collection, newest.first.toString())
    }

    /**
     * Rawr 17U fork: the newest Rawr capture of either kind - a photo or a video (HEVC / APV / DV files; a RAW
     * recording is a folder of frames and is not looked for). The gallery button in VIDEO shows what was just shot.
     */
    fun findLatestRawrMedia(): Uri? {
        val image = findLatestRawrImage()
        val video = runCatching { latestRawrVideo() }.getOrNull() ?: return image
        if (image == null) return video.first
        val imageAdded = runCatching {
            context.contentResolver.query(image, arrayOf(MediaStore.MediaColumns.DATE_ADDED), null, null, null)?.use {
                if (it.moveToFirst()) it.getLong(0) else 0L
            }
        }.getOrNull() ?: 0L
        return if (video.second > imageAdded) video.first else image
    }

    private fun latestRawrVideo(): Pair<Uri, Long>? {
        val collection = MediaStore.Video.Media.EXTERNAL_CONTENT_URI
        return context.contentResolver.query(
            collection,
            arrayOf(MediaStore.Video.Media._ID, MediaStore.Video.Media.DATE_ADDED),
            "${MediaStore.Video.Media.DISPLAY_NAME} LIKE ? AND ${MediaStore.Video.Media.IS_PENDING} = 0",
            arrayOf("RAWR_%"),
            "${MediaStore.Video.Media.DATE_ADDED} DESC, ${MediaStore.Video.Media._ID} DESC"
        )?.use { c ->
            var found: Pair<Uri, Long>? = null
            var looked = 0
            while (found == null && looked++ < 20 && c.moveToNext()) {
                val uri = Uri.withAppendedPath(collection, c.getLong(0).toString())
                if (opens(uri)) found = uri to c.getLong(1)
            }
            found
        }
    }

    /**
     * The row's file is there: only a missing file counts against it (a stale row's open throws FileNotFoundException).
     * Any other refusal (a file another build of the app saved, not readable by this one) leaves the row in: the
     * gallery app opens it, not Rawr.
     */
    private fun opens(uri: Uri): Boolean = try {
        context.contentResolver.openFileDescriptor(uri, "r")?.use { true } ?: true
    } catch (_: java.io.FileNotFoundException) {
        false
    } catch (_: Exception) {
        true
    }

    // Rawr 17U fork (Paulo, Dec 13: after deleting the day's photos in Google Photos the gallery button still showed
    // the last one and opened a black screen): a photo deleted from a gallery goes to the trash, where its file still
    // opens. MediaStore's queries leave trashed items out, so the remembered photo counts only while a query finds it.
    private fun rememberedJpeg(): Uri? =
        prefs.getString("latest_jpeg_uri", null)?.let(Uri::parse)?.takeIf { remembered ->
            runCatching {
                // A query by the row's own id can still return a trashed row: its IS_TRASHED is checked too.
                context.contentResolver.query(remembered,
                    arrayOf(MediaStore.MediaColumns._ID, MediaStore.MediaColumns.IS_TRASHED), null, null, null)
                    ?.use { it.moveToFirst() && it.getInt(1) == 0 } ?: false
            }.getOrDefault(false).also { android.util.Log.i("RawrGallery", "GALLERY_REMEMBERED $remembered usable=$it") }
        }

    /** True for DNG content (loadThumbnail cannot decode most RAWs). */
    fun isDng(uri: Uri): Boolean =
        context.contentResolver.getType(uri)?.let { it == "image/x-adobe-dng" || it == "image/dng" || it == "image/x-dng" } == true
}
