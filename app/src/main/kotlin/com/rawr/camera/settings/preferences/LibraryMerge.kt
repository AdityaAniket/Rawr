package com.rawr.camera.settings.preferences

import com.rawr.camera.settings.model.AgxLook
import com.rawr.camera.settings.model.FilmPreset
import com.rawr.camera.settings.model.ImportedLutProfile
import com.rawr.camera.settings.model.ImportedLutStage
import com.rawr.camera.settings.model.LensProfile
import com.rawr.camera.settings.model.LookLibrary
import com.rawr.camera.settings.model.LookSettings
import com.rawr.camera.settings.model.SavedLook
import java.util.UUID

/**
 * Adding a backup's libraries to the ones already on the phone. An item counts as already there by what is in
 * it, never by id (every import makes a new id, so the same LUT has a different id on every phone) and never by
 * name (people rename). Mine always stay as they are; the backup only brings what is new.
 */
internal object LibraryMerge {
    /** What to add and how many of the backup's items were left out because they are already there. */
    class Result<T>(val added: List<T>, val skipped: Int, val idMap: Map<String, String> = emptyMap())

    /** [name], or "name (2)", "name (3)"… so a new item never shares a name with one that is there. */
    fun uniqueName(name: String, taken: Set<String>): String {
        if (name !in taken) return name
        var n = 2
        while ("$name ($n)" in taken) n++
        return "$name ($n)"
    }

    private fun freshId(id: String, taken: Set<String>) = if (id in taken) UUID.randomUUID().toString() else id

    fun agxLooks(backup: List<AgxLook>, mine: List<AgxLook>): Result<AgxLook> {
        val have = mine.mapTo(mutableSetOf()) { it.base to it.values }
        val names = mine.mapTo(mutableSetOf()) { it.name }
        val ids = mine.mapTo(mutableSetOf()) { it.id }
        val added = backup.filter { have.add(it.base to it.values) }.map { look ->
            val name = uniqueName(look.name, names).also { names += it }
            val id = freshId(look.id, ids).also { ids += it }
            look.copy(id = id, name = name)
        }
        return Result(added, backup.size - added.size)
    }

    fun filmPresets(backup: List<FilmPreset>, mine: List<FilmPreset>): Result<FilmPreset> {
        val have = mine.mapTo(mutableSetOf()) { it.look }
        val names = mine.mapTo(mutableSetOf()) { it.name }
        val ids = mine.mapTo(mutableSetOf()) { it.id }
        val added = backup.filter { have.add(it.look) }.map { preset ->
            val name = uniqueName(preset.name, names).also { names += it }
            val id = freshId(preset.id, ids).also { ids += it }
            preset.copy(id = id, name = name)
        }
        return Result(added, backup.size - added.size)
    }

    /** A lens is what it is set up to do: everything but its name, whether it is switched on and its place on the lens bar. */
    private fun lensIdentity(lens: LensProfile) = lens.copy(name = "", enabled = true, ownButton = false)

    /**
     * A lens is the same when it is set up the same way, whatever it is called. One with the same name and
     * camera but other tuning (camera profiles, streams, vendor keys) is a different lens and comes in as
     * "Name (2)": tuned lenses are what people share. Lenses from another phone model come in switched off:
     * their camera ids may not exist here, and a lens the camera cannot open must not be the one in use.
     */
    fun lenses(backup: List<LensProfile>, mine: List<LensProfile>, sameModel: Boolean): Result<LensProfile> {
        val have = mine.mapTo(mutableSetOf()) { lensIdentity(it) }
        val names = mine.mapTo(mutableSetOf()) { it.name }
        val added = backup.filter { have.add(lensIdentity(it)) }.map { lens ->
            val name = uniqueName(lens.name, names).also { names += it }
            lens.copy(name = name, enabled = lens.enabled && sameModel)
        }
        return Result(added, backup.size - added.size)
    }

    /**
     * What makes a LUT profile what it is: its settings and the data of its files, but not its id, its name or
     * where its files are kept. [fileKey] says what is in a stage's file (a hash of its normalised lines).
     */
    fun lutIdentity(profile: ImportedLutProfile, fileKey: (ImportedLutStage) -> String): ImportedLutProfile =
        profile.copy(id = "", name = "", stages = profile.stages.map { ImportedLutStage("", "", fileKey(it)) })

    /** The backup's LUT profiles that are not on the phone yet, in order, with ids and names made unique. */
    fun luts(
        backup: List<ImportedLutProfile>,
        backupKey: (ImportedLutStage) -> String,
        mine: List<ImportedLutProfile>,
        myKey: (ImportedLutStage) -> String
    ): Result<ImportedLutProfile> {
        val have = mine.associateTo(mutableMapOf()) { lutIdentity(it, myKey) to it.id }
        val names = mine.mapTo(mutableSetOf()) { it.name }
        val ids = mine.mapTo(mutableSetOf()) { it.id }
        // Where each of the backup's ids ends up: on the profile already here, or on the new one (its id may change).
        val idMap = mutableMapOf<String, String>()
        val added = mutableListOf<ImportedLutProfile>()
        for (profile in backup) {
            val identity = lutIdentity(profile, backupKey)
            val existing = have[identity]
            if (existing != null) { idMap[profile.id] = existing; continue }
            val name = uniqueName(profile.name, names).also { names += it }
            val id = freshId(profile.id, ids).also { ids += it }
            have[identity] = id
            idMap[profile.id] = id
            added += profile.copy(id = id, name = name)
        }
        return Result(added, backup.size - added.size, idMap)
    }

    /** [look] with its LUT ids moved along [idMap] (an id the map does not know stays). */
    fun withLutIds(look: LookSettings, idMap: Map<String, String>): LookSettings = look.copy(
        technicalLutId = look.technicalLutId?.let { idMap[it] ?: it },
        lookLutId = look.lookLutId?.let { idMap[it] ?: it }
    )

    /**
     * The backup's own looks (not the built-in ones) that are not in [mine] yet. A look is already there when
     * its settings are the same, whatever it is called; its LUT ids are first moved along [lutIds] to the ids
     * they have on this phone.
     */
    fun looks(backup: List<SavedLook>, mine: LookLibrary, lutIds: Map<String, String>): Result<SavedLook> {
        var library = mine
        var skipped = 0
        for (saved in backup) {
            if (saved.builtIn) continue
            val look = withLutIds(saved.look, lutIds)
            if (library.looks.any { it.look == look }) { skipped++; continue }
            val id = if (library.byId(saved.id) == null) saved.id else UUID.randomUUID().toString()
            library = library.add(saved.name, look, id)
        }
        return Result(library.looks.drop(mine.looks.size), skipped)
    }
}

/** A hash of what a .cube holds once normalised; an unreadable file matches nothing. */
internal fun cubeContentKey(file: java.io.File): String =
    runCatching {
        val lines = file.bufferedReader().useLines { CubeNormalizer.normalize(it) }
        java.security.MessageDigest.getInstance("SHA-256").digest(lines.joinToString("\n").toByteArray())
            .joinToString("") { "%02x".format(it) }
    }.getOrElse { "unreadable:" + file.path }
