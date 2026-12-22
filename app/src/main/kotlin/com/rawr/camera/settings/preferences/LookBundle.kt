package com.rawr.camera.settings.preferences

import android.content.Context
import com.rawr.camera.settings.model.ImportedLutProfile
import com.rawr.camera.settings.model.ImportedLutStage
import com.rawr.camera.settings.model.LookSettings
import com.rawr.camera.settings.model.LookTonemap
import java.io.File
import java.io.InputStream
import java.util.UUID
import java.util.zip.ZipEntry
import java.util.zip.ZipInputStream
import java.util.zip.ZipOutputStream

/**
 * A look that uses imported LUTs, as one zip: the look file ("look.json", the same text a plain look file holds),
 * the LUT profiles' settings ("luts.txt") and the .cube files under "luts/". A look with no LUT stays a plain file.
 * The look names its LUTs by the ids they have on this phone; importing moves them to the ids they get on the
 * other phone, reusing a LUT that is already there (same contents) instead of adding a copy.
 */
internal object LookBundle {
    const val MIME = "application/zip"
    private const val LOOK_ENTRY = "look.json"
    private const val LUTS_ENTRY = "luts.txt"
    private const val LUT_DIR = "luts/"
    private const val LUT_FILES_PATH = "lut_profiles/files"
    private const val MAX_TEXT_BYTES = 256 * 1024
    private const val MAX_CUBE_BYTES = 32L * 1024 * 1024
    private const val MAX_TOTAL_BYTES = 160L * 1024 * 1024
    private val SAFE_NAME = Regex("[A-Za-z0-9._-]+")

    /** The imported LUT profiles [look] uses, from [mine] (an id that is not there is left out). */
    fun lutsUsedBy(look: LookSettings, mine: List<ImportedLutProfile>): List<ImportedLutProfile> =
        look.lutIds().mapNotNull { id -> mine.firstOrNull { it.id == id } }

    /** The LUT ids [look] uses that are not in [mine]. */
    fun missingLuts(look: LookSettings, mine: List<ImportedLutProfile>): List<String> =
        look.missingLutIds(mine.map { it.id })

    /** Writes the zip to [out]. */
    fun write(context: Context, name: String, look: LookSettings, profiles: List<ImportedLutProfile>, out: File) {
        val flat = profiles.map { p ->
            p.copy(stages = p.stages.map { it.copy(relativePath = "$LUT_FILES_PATH/${File(it.relativePath).name}") })
        }
        ZipOutputStream(out.outputStream().buffered()).use { zip ->
            fun text(entry: String, value: String) {
                zip.putNextEntry(ZipEntry(entry)); zip.write(value.toByteArray()); zip.closeEntry()
            }
            text(LOOK_ENTRY, LookFileCodec.exportLook(name, look))
            text(LUTS_ENTRY, LutProfileCodec.encode(flat))
            profiles.flatMap { it.stages }.map { it.relativePath }.distinct().forEach { path ->
                val file = File(context.filesDir, path)
                require(file.isFile) { "A LUT file of this look is missing" }
                zip.putNextEntry(ZipEntry(LUT_DIR + file.name))
                file.inputStream().use { it.copyTo(zip) }
                zip.closeEntry()
            }
        }
    }

    /** True when [head] (the first bytes of a file) starts a zip. */
    fun isZip(head: ByteArray) = head.size >= 4 && head[0] == 'P'.code.toByte() && head[1] == 'K'.code.toByte() &&
        head[2] == 3.toByte() && head[3] == 4.toByte()

    class Staged(val name: String, val look: LookSettings, val profiles: List<ImportedLutProfile>, val dir: File)

    /** Unpacks [input] into a fresh folder under the cache; the caller deletes [Staged.dir] when done. */
    fun read(context: Context, input: InputStream): Staged {
        val dir = File(context.cacheDir, "look_import_${UUID.randomUUID()}").apply { mkdirs() }
        try {
            var lookText: String? = null
            var lutsText: String? = null
            var total = 0L
            ZipInputStream(input.buffered()).use { zip ->
                while (true) {
                    val entry = zip.nextEntry ?: break
                    if (entry.isDirectory) continue
                    val limit = if (entry.name.startsWith(LUT_DIR)) MAX_CUBE_BYTES else MAX_TEXT_BYTES.toLong()
                    val bytes = ByteArray(8192)
                    val sink = java.io.ByteArrayOutputStream()
                    var target: java.io.OutputStream = sink
                    var written = 0L
                    val cube = if (entry.name.startsWith(LUT_DIR)) entry.name.removePrefix(LUT_DIR) else null
                    if (cube != null) {
                        require(cube.matches(SAFE_NAME) && cube.endsWith(".cube", true)) { "Not a Rawr look file" }
                        target = File(dir, cube).outputStream().buffered()
                    } else if (entry.name != LOOK_ENTRY && entry.name != LUTS_ENTRY) continue
                    target.use {
                        while (true) {
                            val n = zip.read(bytes)
                            if (n < 0) break
                            written += n; total += n
                            require(written <= limit && total <= MAX_TOTAL_BYTES) { "Look file is too large" }
                            it.write(bytes, 0, n)
                        }
                    }
                    when (entry.name) {
                        LOOK_ENTRY -> lookText = String(sink.toByteArray())
                        LUTS_ENTRY -> lutsText = String(sink.toByteArray())
                    }
                }
            }
            val imported = LookFileCodec.import(requireNotNull(lookText) { "Not a Rawr look file" })
            require(imported is ImportedLook.Look) { "Not a Rawr look file" }
            val profiles = LutProfileCodec.decodeBackup(lutsText.orEmpty())
            profiles.flatMap { it.stages }.forEach { stage ->
                val name = stage.relativePath.removePrefix("$LUT_FILES_PATH/")
                require(stage.relativePath == "$LUT_FILES_PATH/$name" && name.matches(SAFE_NAME) && File(dir, name).isFile) {
                    "Look file is incomplete"
                }
            }
            profiles.forEach { require(it.id.matches(SAFE_NAME)) { "Not a Rawr look file" } }
            return Staged(imported.name, imported.look, profiles, dir)
        } catch (t: Throwable) {
            dir.deleteRecursively()
            throw t
        }
    }

    class Installed(val name: String, val look: LookSettings, val newProfiles: List<ImportedLutProfile>)

    /**
     * Puts the bundle's LUTs on this phone: one that is already in [mine] (same contents) is reused, the rest are
     * installed as new profiles. The look comes back with its LUT ids moved to this phone's. Always clears the
     * staging folder.
     */
    fun install(context: Context, staged: Staged, mine: List<ImportedLutProfile>): Installed {
        val installed = mutableListOf<File>()
        try {
            val result = LibraryMerge.luts(
                staged.profiles, { stage -> cubeContentKey(File(staged.dir, File(stage.relativePath).name)) },
                mine, { stage -> cubeContentKey(File(context.filesDir, stage.relativePath)) }
            )
            val dir = File(context.filesDir, LUT_FILES_PATH).apply { check(mkdirs() || isDirectory) }
            val copies = mutableMapOf<String, String>()
            val profiles = result.added.map { profile ->
                profile.copy(stages = profile.stages.map { stage ->
                    val path = copies.getOrPut(stage.relativePath) {
                        val source = File(staged.dir, File(stage.relativePath).name)
                        val lines = source.bufferedReader().useLines { CubeNormalizer.normalize(it) }
                        val target = File(dir, "${UUID.randomUUID()}.cube")
                        installed += target
                        target.bufferedWriter().use { out -> lines.forEach { out.write(it); out.newLine() } }
                        "$LUT_FILES_PATH/${target.name}"
                    }
                    ImportedLutStage(UUID.randomUUID().toString(), stage.fileName, path)
                })
            }
            return Installed(staged.name, LibraryMerge.withLutIds(staged.look, result.idMap), profiles)
        } catch (t: Throwable) {
            installed.forEach { it.delete() }
            throw t
        } finally {
            staged.dir.deleteRecursively()
        }
    }
}
