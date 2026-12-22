package com.rawr.camera.burst

import android.content.ContentUris
import android.content.ContentValues
import android.content.Context
import android.media.ExifInterface
import android.net.Uri
import android.provider.MediaStore
import java.io.File

/**
 * OpenCV exposure fusion and the bracket RAW merge (pano/StackJni.cpp in librawrcam_pano, from apos-fandango's
 * rawr-xiaomi14u, main 656564fe: deghosting, dark frames brightened before alignment, the set's DNGs into one linear
 * 16-bit DNG).
 */
internal object FrameStackNative {
    private val loaded: Boolean by lazy { runCatching { System.loadLibrary("rawrcam_pano") }.isSuccess }
    val available: Boolean get() = loaded

    interface Progress {
        /** False stops the merge. */
        fun onProgress(done: Int, total: Int): Boolean
    }

    /**
     * A bracket set (EV order) fused into one photo (exposure fusion, Mertens et al.), [ref] = the frame nearest the
     * meter; [alignMode] 0 off, 1 handheld (homography), 2 tripod (shift). "OK|…" or why not.
     */
    external fun fuseHdr(
        paths: Array<String>, ref: Int, alignMode: Int, outPath: String, quality: Int, strength: Float,
        /** The frames' EVs (deghosting needs them) and where to write an UltraHDR gain map (null: none). */
        evs: DoubleArray?, gainPath: String?,
        /** Leave out frames where something moved against the 0 EV frame. */
        deghost: Boolean, progress: Progress?
    ): String

    /** The set's DNGs (EV order) into one linear 16-bit DNG with the whole set's range. "OK|…" or why not. */
    external fun mergeRawHdr(paths: Array<String>, evs: DoubleArray, ref: Int, alignMode: Int, outPath: String, deghost: Boolean, progress: Progress?): String
}

/**
 * Rawr 17U fork: a BRACKET set's JPEGs merged into one HDR JPEG on the phone, after the set (apos-fandango's HDR merge
 * from rawr-xiaomi14u, his StackJni fuseHdr and FrameStack.mergeHdr: exposure fusion, each frame aligned to its
 * neighbour and chained to the one nearest the meter). The set's photos are named "…_BKT<tag>_01" … (darkest first);
 * the merge is "…_BKT<tag>_HDR.jpg" beside them, with the middle photo's EXIF. The photos stay.
 */
internal object BracketHdr {
    data class Frame(val uri: Uri, val name: String, val relativePath: String)

    /**
     * The set's merges as the BRACKET row's HDR key asks: the JPEGs fused ([jpeg]) and / or the DNGs into one linear
     * DNG ([dng]); returns a line for the row.
     */
    fun mergeSet(context: Context, tag: String, count: Int, startedAtMillis: Long, evs: List<Double>,
                 jpeg: Boolean, dng: Boolean): String {
        val parts = mutableListOf<String>()
        if (jpeg) parts += merge(context, tag, count, startedAtMillis, evs)
        if (dng) parts += mergeDng(context, tag, count, startedAtMillis, evs)
        return parts.joinToString(" · ")
    }

    /** The ref: the photo nearest the meter's exposure (CENTRE can move the set off it). */
    private fun refOf(evs: List<Double>, size: Int): Int =
        if (evs.size == size) evs.withIndex().minByOrNull { kotlin.math.abs(it.value) }!!.index else size / 2

    /** Waits for the set's [count] JPEGs, merges them; returns a line for the BRACKET row. */
    fun merge(context: Context, tag: String, count: Int, startedAtMillis: Long, evs: List<Double> = emptyList()): String {
        if (!FrameStackNative.available) return "HDR merge not available"
        val frames = waitFor(context, tag, count, startedAtMillis)
        if (frames.size < 2) return if (frames.isEmpty()) "HDR needs JPEG photos" else com.rawr.camera.i18n.tr("HDR: only %d JPEG").format(frames.size)
        val resolver = context.contentResolver
        val dir = File(context.cacheDir, "bracket_$tag").apply { mkdirs() }
        try {
            val paths = frames.mapIndexed { i, f ->
                val out = File(dir, "%02d.jpg".format(i + 1))
                resolver.openInputStream(f.uri)?.use { input -> out.outputStream().use { input.copyTo(it) } }
                out.absolutePath
            }
            val ref = refOf(evs, frames.size)
            val temp = File(dir, "hdr.jpg")
            val began = android.os.SystemClock.uptimeMillis()
            val known = evs.size == frames.size
            val summary = FrameStackNative.fuseHdr(paths.toTypedArray(), ref, 1, temp.absolutePath, 95, 1f,
                if (known) evs.toDoubleArray() else null, null, known, null).substringBefore('\t')
            android.util.Log.i("RawrBracket", "BRACKET_HDR tag=$tag frames=${frames.size} result=$summary " +
                "ms=${android.os.SystemClock.uptimeMillis() - began}")
            if (!summary.startsWith("OK|")) return "HDR failed: $summary"
            val first = frames.first()
            val name = first.name.replace(Regex("_\\d+(_MF\\d+)?(\\.jpe?g)$", RegexOption.IGNORE_CASE), "_HDR$2")
            val uri = resolver.insert(MediaStore.Images.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY),
                ContentValues().apply {
                    put(MediaStore.Images.Media.DISPLAY_NAME, name)
                    put(MediaStore.Images.Media.MIME_TYPE, "image/jpeg")
                    put(MediaStore.Images.Media.RELATIVE_PATH, first.relativePath)
                    put(MediaStore.Images.Media.IS_PENDING, 1)
                }) ?: return "HDR: can't save"
            resolver.openOutputStream(uri)?.use { out -> temp.inputStream().use { it.copyTo(out) } }
            copyExif(context, File(paths[ref]), uri, "HDR merge of ${summary.removePrefix("OK|")} (exposure fusion)")
            resolver.update(uri, ContentValues().apply { put(MediaStore.Images.Media.IS_PENDING, 0) }, null, null)
            // Rawr 17U fork: the photo frame on the merged HDR (the set's shots stay bare).
            com.rawr.camera.frame.PhotoFrames.onPublished(context, uri, 97, com.rawr.camera.ui.LookSheetState.label.uppercase(), merged = true)
            return "HDR saved"
        } finally {
            dir.deleteRecursively()
        }
    }

    /** Waits for the set's [count] DNGs, merges them into "…_BKT<tag>_HDR.dng" beside them. */
    fun mergeDng(context: Context, tag: String, count: Int, startedAtMillis: Long, evs: List<Double>): String {
        if (!FrameStackNative.available) return "DNG merge not available"
        val frames = waitFor(context, tag, count, startedAtMillis, dng = true)
        if (frames.size < 2) return if (frames.isEmpty()) "HDR DNG needs DNG photos" else com.rawr.camera.i18n.tr("HDR DNG: only %d DNG").format(frames.size)
        val resolver = context.contentResolver
        val dir = File(context.cacheDir, "bracket_dng_$tag").apply { mkdirs() }
        try {
            val paths = frames.mapIndexed { i, f ->
                val out = File(dir, "%02d.dng".format(i + 1))
                resolver.openInputStream(f.uri)?.use { input -> out.outputStream().use { input.copyTo(it) } }
                out.absolutePath
            }
            val temp = File(dir, "hdr.dng")
            val began = android.os.SystemClock.uptimeMillis()
            val known = evs.size == frames.size
            val summary = FrameStackNative.mergeRawHdr(paths.toTypedArray(),
                (if (known) evs else List(frames.size) { 0.0 }).toDoubleArray(), refOf(evs, frames.size), 1,
                temp.absolutePath, true, null)
            android.util.Log.i("RawrBracket", "BRACKET_HDR_DNG tag=$tag frames=${frames.size} result=$summary " +
                "ms=${android.os.SystemClock.uptimeMillis() - began}")
            if (!summary.startsWith("OK|")) return "HDR DNG failed: $summary"
            val first = frames.first()
            val name = first.name.replace(Regex("_\\d+(_MF\\d+)?(\\.dng)$", RegexOption.IGNORE_CASE), "_HDR$2")
            val uri = resolver.insert(MediaStore.Images.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY),
                ContentValues().apply {
                    put(MediaStore.Images.Media.DISPLAY_NAME, name)
                    put(MediaStore.Images.Media.MIME_TYPE, "image/x-adobe-dng")
                    put(MediaStore.Images.Media.RELATIVE_PATH, first.relativePath)
                    put(MediaStore.Images.Media.IS_PENDING, 1)
                }) ?: return "HDR DNG: can't save"
            resolver.openOutputStream(uri)?.use { out -> temp.inputStream().use { it.copyTo(out) } }
            resolver.update(uri, ContentValues().apply { put(MediaStore.Images.Media.IS_PENDING, 0) }, null, null)
            return "DNG saved"
        } finally {
            dir.deleteRecursively()
        }
    }

    private fun waitFor(context: Context, tag: String, count: Int, startedAtMillis: Long, dng: Boolean = false): List<Frame> {
        var last = emptyList<Frame>()
        val deadline = System.currentTimeMillis() + 60_000L
        while (System.currentTimeMillis() < deadline) {
            last = query(context, tag, startedAtMillis, dng)
            if (last.size >= count) return last
            Thread.sleep(500L)
        }
        return last
    }

    private fun query(context: Context, tag: String, startedAtMillis: Long, dng: Boolean = false): List<Frame> {
        val collection = MediaStore.Images.Media.getContentUri(MediaStore.VOLUME_EXTERNAL)
        val out = mutableListOf<Frame>()
        val pattern = if (dng) Regex("_BKT${tag}_(\\d+)(_MF\\d+)?\\.dng$", RegexOption.IGNORE_CASE)
            else Regex("_BKT${tag}_(\\d+)(_MF\\d+)?\\.jpe?g$", RegexOption.IGNORE_CASE)
        context.contentResolver.query(collection,
            arrayOf(MediaStore.Images.Media._ID, MediaStore.Images.Media.DISPLAY_NAME, MediaStore.Images.Media.RELATIVE_PATH),
            "${MediaStore.Images.Media.DISPLAY_NAME} LIKE ? AND ${MediaStore.Images.Media.MIME_TYPE} = ? AND " +
                "${MediaStore.Images.Media.DATE_ADDED} >= ?",
            arrayOf("%_BKT${tag}_%", if (dng) "image/x-adobe-dng" else "image/jpeg", ((startedAtMillis / 1000L) - 5L).toString()), null)?.use { c ->
            while (c.moveToNext()) {
                val name = c.getString(1) ?: continue
                if (!pattern.containsMatchIn(name)) continue
                out += Frame(ContentUris.withAppendedId(collection, c.getLong(0)), name, c.getString(2) ?: "DCIM/Camera/")
            }
        }
        return out.sortedBy { pattern.find(it.name)?.groupValues?.get(1)?.toIntOrNull() ?: 0 }
    }

    @Suppress("DEPRECATION") // TAG_ISO_SPEED_RATINGS: the framework ExifInterface has no newer name for 0x8827.
    private fun copyExif(context: Context, from: File, to: Uri, description: String) {
        runCatching {
            val source = ExifInterface(from.path)
            context.contentResolver.openFileDescriptor(to, "rw")?.use { pfd ->
                val target = ExifInterface(pfd.fileDescriptor)
                listOf(
                    ExifInterface.TAG_MAKE, ExifInterface.TAG_MODEL, ExifInterface.TAG_DATETIME,
                    ExifInterface.TAG_DATETIME_ORIGINAL, ExifInterface.TAG_DATETIME_DIGITIZED,
                    ExifInterface.TAG_OFFSET_TIME, ExifInterface.TAG_OFFSET_TIME_ORIGINAL,
                    ExifInterface.TAG_F_NUMBER, ExifInterface.TAG_ISO_SPEED_RATINGS, ExifInterface.TAG_FOCAL_LENGTH,
                    ExifInterface.TAG_FOCAL_LENGTH_IN_35MM_FILM, ExifInterface.TAG_WHITE_BALANCE,
                    ExifInterface.TAG_GPS_LATITUDE, ExifInterface.TAG_GPS_LATITUDE_REF,
                    ExifInterface.TAG_GPS_LONGITUDE, ExifInterface.TAG_GPS_LONGITUDE_REF, ExifInterface.TAG_SOFTWARE
                ).forEach { tag -> source.getAttribute(tag)?.let { target.setAttribute(tag, it) } }
                // OpenCV wrote the pixels upright.
                target.setAttribute(ExifInterface.TAG_ORIENTATION, ExifInterface.ORIENTATION_NORMAL.toString())
                target.setAttribute(ExifInterface.TAG_IMAGE_DESCRIPTION, description)
                target.setAttribute(ExifInterface.TAG_USER_COMMENT, description)
                target.saveAttributes()
            }
        }
    }
}
