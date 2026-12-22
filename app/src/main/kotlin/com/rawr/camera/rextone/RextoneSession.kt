package com.rawr.camera.rextone

import android.app.Application
import android.net.Uri
import com.rawr.camera.renderer.RenderJob
import com.rawr.camera.renderer.RendererPreviewSession
import com.rawr.camera.renderer.RendererRecipe
import com.rawr.camera.renderer.RendererStore
import com.rawr.camera.settings.model.LookReference
import com.rawr.camera.settings.model.SettingsValues
import kotlinx.coroutines.launch
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow

/** Reference pictures are limited to this size: about 12.5 MP, with margin for 4:3 sensors rounded up. */
const val REFERENCE_MAX_PIXELS = 13_000_000L

/** A DNG of this size or more is never a reference (a 12.5 MP file is about 25 MB, well below this). */
const val REFERENCE_MAX_BYTES = 80L * 1024 * 1024

/**
 * The picture Rextone judges a look on: one reference at a time, rendered by the renderer's own preview session so what
 * is shown is what a render produces. References are copies the renderer keeps as hidden jobs (never listed in its queue).
 * Create on the main thread and [close] when the screen goes away.
 */
private const val CACHE_PREFIX = "input.dng.linear-lsc"
private const val CORRECTED_PREFIX = "input.dng.linear-lsc-bl"

/**
 * The files of one reference's folder to delete: the full-size demosaic (and what is rendered from it) unless
 * [keepDemosaic], and, once caches under the corrected black level exist, every cache under the old names. Files being
 * written (.tmp) and anything that is not a renderer cache are never listed.
 */
internal fun referenceCacheVictims(names: List<String>, keepDemosaic: Boolean): Set<String> {
    val corrected = names.any { it.startsWith(CORRECTED_PREFIX) }
    return names.filter { name ->
        !name.endsWith(".tmp") && name.startsWith(CACHE_PREFIX) &&
            ((name.contains(".Amaze-") && !keepDemosaic) || (corrected && !name.startsWith(CORRECTED_PREFIX)))
    }.toSet()
}

internal class RextoneSession(application: Application, private val onError: (String?) -> Unit) : AutoCloseable {
    private val store = RendererStore.get(application)
    private val thumbnails = android.util.LruCache<String, android.graphics.Bitmap>(24)
    private val previousVisible = store.visible
    private var current: RenderJob? = null
    private var session: RendererPreviewSession? = null
    private val mutableSession = MutableStateFlow<RendererPreviewSession?>(null)
    val preview: StateFlow<RendererPreviewSession?> = mutableSession.asStateFlow()
    private val mutableJob = MutableStateFlow<RenderJob?>(null)
    /** The reference shown, with the recipe it is being rendered with. */
    val job: StateFlow<RenderJob?> = mutableJob.asStateFlow()
    /** Every hidden reference job still on the phone, by id. */
    val available get() = store.jobs

    init { store.visible = true }

    /**
     * A small picture of the reference, turned the way it is shown; null while the copy is missing. Made once (a
     * compressed DNG has to be decoded for it) and kept next to the copy, so later lists show it at once.
     */
    suspend fun thumbnail(id: String, maxSide: Int = 192): android.graphics.Bitmap? = kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) {
        thumbnails.get(id)?.let { return@withContext it }
        val job = store.jobs.value.firstOrNull { it.id == id } ?: return@withContext null
        val input = store.inputFile(job).takeIf { it.exists() } ?: return@withContext null
        val cache = java.io.File(input.parentFile, "thumb.jpg")
        android.graphics.BitmapFactory.decodeFile(cache.path)?.let { thumbnails.put(id, it); return@withContext it }
        val pixels = com.rawr.camera.renderer.library.ConvertNative.thumbnail(input.path, maxSide) ?: return@withContext null
        val raw = android.graphics.Bitmap.createBitmap(pixels, 2, pixels[0], pixels[0], pixels[1], android.graphics.Bitmap.Config.ARGB_8888)
        val turned = com.rawr.camera.renderer.library.DngLibrary.orient(raw, job.orientation)
        runCatching { cache.outputStream().use { turned.compress(android.graphics.Bitmap.CompressFormat.JPEG, 88, it) } }
        thumbnails.put(id, turned)
        turned
    }

    /**
     * Where the scene's light sits, in quarter-stop bins from -10 to +8 stops around mid-grey (72 counts): the
     * reference decoded small and auto-exposed to a mean of mid-grey, like its thumbnail. Kept next to the copy.
     */
    suspend fun sceneHistogram(id: String): IntArray? = kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) {
        val job = store.jobs.value.firstOrNull { it.id == id } ?: return@withContext null
        val input = store.inputFile(job).takeIf { it.exists() } ?: return@withContext null
        val cache = java.io.File(input.parentFile, "scene_hist.txt")
        runCatching { cache.readText().split(',').map { it.toInt() }.toIntArray() }.getOrNull()?.takeIf { it.size == 72 }
            ?.let { return@withContext it }
        val bins = com.rawr.camera.renderer.library.ConvertNative.sceneHistogram(input.path, 256) ?: return@withContext null
        runCatching { cache.writeText(bins.joinToString(",")) }
        bins
    }

    /** The tone curve of the camera profile embedded in reference [id] (what Profile curve renders with), or null. */
    suspend fun profileToneCurve(id: String): FloatArray? = kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) {
        val job = store.jobs.value.firstOrNull { it.id == id } ?: return@withContext null
        val input = store.inputFile(job).takeIf { it.exists() } ?: return@withContext null
        com.rawr.camera.renderer.library.ConvertNative.dcpToneCurve(input.path)
    }

    /** The references that keep their full-size demosaic on disk: the one shown and the one before it. */
    private val recent = ArrayDeque<String>()
    private val trimScope = kotlinx.coroutines.CoroutineScope(kotlinx.coroutines.SupervisorJob() + kotlinx.coroutines.Dispatchers.IO)

    /**
     * References are kept for good, so only what is needed to open one quickly stays: the DNG copy, its thumbnail and
     * histogram, the 16-bit raw copy and the small preview. The full-size demosaic (about 100 MB a picture, rebuilt in a
     * second or two) is kept for the pictures in [keep] only, and caches left under names that a corrected black level
     * replaced are dropped.
     */
    private fun trimCaches(keep: Set<String>) {
        for (job in store.jobs.value) {
            if (!job.isReference) continue
            val files = store.inputFile(job).parentFile?.listFiles() ?: continue
            val victims = referenceCacheVictims(files.map { it.name }, keepDemosaic = job.id in keep)
            for (file in files) if (file.name in victims) runCatching { file.delete() }
        }
    }

    /** Makes [id] the picture shown; false when its copy is gone (the user has to pick it again). */
    suspend fun select(id: String?): Boolean {
        if (id == current?.id) return true
        session?.close(); session = null; mutableSession.value = null
        current = null; mutableJob.value = null
        if (id == null) return true
        store.awaitReady()
        // Reading every job file from disk is only needed when the picture is not in the list yet.
        fun known() = store.jobs.value.firstOrNull { it.id == id && it.isReference && it.width > 0 }
        if (known() == null) kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) { store.refresh() }
        val job = known() ?: return false
        current = job
        mutableJob.value = job
        session = RendererPreviewSession(job, store, onError).also { mutableSession.value = it }
        recent.remove(id); recent.addFirst(id)
        while (recent.size > 2) recent.removeLast()
        val keep = recent.toSet()
        trimScope.launch { trimCaches(keep) }
        return true
    }

    /**
     * The reference's draft with [values]' look and render settings put in: the look, the per-profile tones (render
     * exposure) and the imported LUTs come from the settings, not from the copy made when the reference was added.
     */
    private fun draftFor(job: RenderJob, values: SettingsValues): String {
        val base = RendererRecipe.decode(job.draft, values).copy(
            captureModeId = "photo", imageTone = values.imageTone, rawrBaseTone = values.rawrBaseTone, srgbTone = values.srgbTone,
            rec709Tone = values.rec709Tone, agxTone = values.agxTone, userLutProfiles = values.userLutProfiles
        )
        return RendererRecipe.encode(base.copy(lookEngineEnabled = true, look = values.effectiveLook()).lookResolved())
    }

    /** Renders [values]' look on the reference shown. The recipe is the reference's own with the look put in. */
    fun applyLook(values: SettingsValues) {
        val job = current ?: return
        val next = job.copy(draft = draftFor(job, values))
        if (next.draft == mutableJob.value?.draft) return
        mutableJob.value = next
        session?.updateJob(next)
    }

    private val sheetTiles = HashMap<String, Pair<List<Any?>, android.graphics.Bitmap>>()

    /**
     * One small picture of reference [id] with [values]' look, for the contact sheet; null when the copy is gone. It uses
     * the renderer's overview path, so the proxy of the picture is built (or reused) like for the main viewer. A tile made
     * with the same look and tones is reused, so opening the sheet again renders nothing that has not changed.
     */
    suspend fun sheetTile(id: String, values: SettingsValues, edge: Int = 480): android.graphics.Bitmap? {
        val job = store.jobs.value.firstOrNull { it.id == id && it.isReference && it.width > 0 } ?: return null
        val key = listOf(values.effectiveLook(), values.rawrBaseTone, values.srgbTone, values.rec709Tone, values.agxTone, values.userLutProfiles, edge)
        sheetTiles[id]?.takeIf { it.first == key }?.let { return it.second }
        val next = job.copy(draft = draftFor(job, values))
        val size = com.rawr.camera.renderer.fittedPreviewSize(next, edge)
        val bitmap = store.previewPixels(next, size, refined = false, waveform = 0).bitmap
        sheetTiles[id] = key to bitmap
        return bitmap
    }

    /**
     * Copies the DNG at [uri] into the app as a reference. Refuses a file over the size limit before copying, and a
     * picture over about 12.5 MP after reading it, or one that cannot be decoded (the copy is then removed).
     */
    suspend fun add(uri: Uri, library: SettingsValues): LookReference {
        store.awaitReady()
        val job = try {
            store.import(uri, library, prefix = RenderJob.REFERENCE_PREFIX, maxBytes = REFERENCE_MAX_BYTES)
        } catch (e: Exception) {
            android.util.Log.w("RawrRextone", "Reference import failed", e)
            throw e
        }
        if (job.width.toLong() * job.height > REFERENCE_MAX_PIXELS) {
            runCatching { store.remove(job) }
            error("Reference pictures can be up to about 12.5 MP; this one is ${"%.1f".format(job.width.toLong() * job.height / 1e6)} MP")
        }
        if (thumbnail(job.id) == null) {
            runCatching { store.remove(job) }
            error("${job.name} could not be decoded. Rextone reads raw DNGs of 10 to 16 bits.")
        }
        return LookReference(job.id, job.name)
    }

    /** Removes the copy of a reference that has been taken off the list. */
    suspend fun delete(id: String) {
        sheetTiles.remove(id)
        if (current?.id == id) select(null)
        store.jobs.value.firstOrNull { it.id == id && it.isReference }?.let { runCatching { store.remove(it) } }
    }

    override fun close() {
        session?.close(); session = null; mutableSession.value = null
        // Leaving the screen keeps one full-size demosaic (the last picture shown); the rest rebuild when needed.
        val last = recent.firstOrNull()
        trimScope.launch { trimCaches(setOfNotNull(last)) }
        store.cancelPreview()
        store.visible = previousVisible
        store.releasePreview()
    }
}
