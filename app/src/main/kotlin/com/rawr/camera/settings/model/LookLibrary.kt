package com.rawr.camera.settings.model

import org.json.JSONArray
import org.json.JSONObject
import java.util.UUID

/**
 * A look in the user's list. [builtIn] looks ship with the app: they cannot be edited, renamed or deleted, only
 * duplicated and hidden. [enabled] = shown in the viewfinder; hidden looks stay in the list.
 */
data class SavedLook(
    val id: String,
    val name: String,
    val look: LookSettings,
    val enabled: Boolean = true
) {
    val builtIn: Boolean get() = id in BuiltInLooks.ids
}

/** The looks every install has (three on the 17 Ultra, two elsewhere). Their settings come from code, so an app update can improve them. */
object BuiltInLooks {
    const val NTRL_ID = "builtin:ntrl"
    const val AGX_RAWR_ID = "builtin:agx_rawr"
    const val RAWR_17U_ID = "builtin:rawr_17u"

    /** Rawr 17U fork: the camera whose light [LookSettings.daylight] was measured on. */
    val on17Ultra: Boolean = android.os.Build.DEVICE == "nezha"

    val Ntrl = SavedLook(NTRL_ID, "RAWR NTRL", LookSettings())
    val AgxRawr = SavedLook(
        AGX_RAWR_ID, "AgX RAWR", LookSettings(tonemap = LookTonemap.AgX, agx = AgxLookData.Rawr)
    )
    /** Rawr 17U fork: RAWR NTRL with the daylight adjustments. */
    val Rawr17U = SavedLook(RAWR_17U_ID, "RAWR 17U LUMA", LookSettings(daylight = true))

    fun forPhone(is17Ultra: Boolean): List<SavedLook> = if (is17Ultra) listOf(Ntrl, Rawr17U, AgxRawr) else listOf(Ntrl, AgxRawr)

    val all: List<SavedLook> = forPhone(on17Ultra)
    val ids: Set<String> = all.map { it.id }.toSet()

    fun byId(id: String): SavedLook? = all.firstOrNull { it.id == id }
}

/**
 * The user's looks in list order (the viewfinder shows the enabled ones in this order). Always holds both built-in
 * looks and at least one enabled look. Every operation returns a new library; a rule that would be broken (editing a
 * built-in, hiding the last enabled look) leaves the library unchanged.
 */
data class LookLibrary(val looks: List<SavedLook> = BuiltInLooks.all) {
    init {
        require(BuiltInLooks.ids.all { id -> looks.any { it.id == id } }) { "built-in looks missing" }
        require(looks.any { it.enabled }) { "no enabled look" }
        require(looks.map { it.id }.distinct().size == looks.size) { "duplicate look ids" }
    }

    val enabled: List<SavedLook> get() = looks.filter { it.enabled }

    fun byId(id: String?): SavedLook? = looks.firstOrNull { it.id == id }

    /** The look in use: [activeId] while it exists and is shown, else the first enabled look. */
    fun resolve(activeId: String?): SavedLook = enabled.firstOrNull { it.id == activeId } ?: enabled.first()

    /** [name] made unique among the looks: "Soft evening" -> "Soft evening 2" -> "Soft evening 3". */
    fun uniqueName(name: String): String = uniqueAmong(name, looks)

    /** A new look at the bottom of the list; its name is made unique. */
    fun add(name: String, look: LookSettings, id: String = newId()): LookLibrary =
        copy(looks = looks + SavedLook(id, uniqueName(name), look))

    /** A copy of [id] right after it ("RAWR NTRL copy"). */
    fun duplicate(id: String, newId: String = newId()): LookLibrary {
        val from = byId(id) ?: return this
        val index = looks.indexOf(from)
        val copy = SavedLook(newId, uniqueName("${from.name} copy"), from.look)
        return copy(looks = looks.take(index + 1) + copy + looks.drop(index + 1))
    }

    /** Renames a user look; a name another look already has gets a number. A blank name changes nothing. */
    fun rename(id: String, name: String): LookLibrary = edit(id) { target ->
        if (name.isBlank()) target else target.copy(name = uniqueAmong(name, looks.filter { it.id != id }))
    }

    /** Writes [look] into the user look [id] (built-in looks cannot be edited). */
    fun save(id: String, look: LookSettings): LookLibrary = edit(id) { it.copy(look = look) }

    fun delete(id: String): LookLibrary {
        val target = byId(id) ?: return this
        if (target.builtIn) return this
        val rest = looks - target
        return if (rest.any { it.enabled }) copy(looks = rest) else this
    }

    /** Show or hide in the viewfinder; the last enabled look cannot be hidden. */
    fun setEnabled(id: String, enabled: Boolean): LookLibrary {
        val target = byId(id) ?: return this
        if (target.enabled == enabled) return this
        val next = looks.map { if (it.id == id) it.copy(enabled = enabled) else it }
        return if (next.any { it.enabled }) copy(looks = next) else this
    }

    /** Moves the look at [from] to position [to] (drag to reorder). */
    fun move(from: Int, to: Int): LookLibrary {
        if (from !in looks.indices || to !in looks.indices || from == to) return this
        val list = looks.toMutableList()
        list.add(to, list.removeAt(from))
        return copy(looks = list)
    }

    private fun uniqueAmong(name: String, others: List<SavedLook>): String {
        val base = name.trim().ifEmpty { "Look" }
        val taken = others.map { it.name.lowercase() }.toSet()
        if (base.lowercase() !in taken) return base
        return generateSequence(2) { it + 1 }.map { "$base $it" }.first { it.lowercase() !in taken }
    }

    private fun edit(id: String, change: (SavedLook) -> SavedLook): LookLibrary {
        val target = byId(id) ?: return this
        if (target.builtIn) return this
        val edited = change(target)
        return if (edited == target) this else copy(looks = looks.map { if (it.id == id) edited else it })
    }

    fun toJson(): JSONArray = JSONArray().apply {
        looks.forEach { saved ->
            put(JSONObject().put("id", saved.id).put("enabled", saved.enabled).apply {
                // Built-in settings come from code; only the user's own looks store them.
                if (!saved.builtIn) put("name", saved.name).put("look", saved.look.toJson())
            })
        }
    }

    companion object {
        fun newId(): String = "look:" + UUID.randomUUID().toString().take(8)

        /** Rawr 17U fork: a list saved before RAWR 17U LUMA existed gets it beside RAWR NTRL, not at the end. */
        internal fun placedAfterNtrl(looks: List<SavedLook>, read: List<SavedLook>): List<SavedLook> {
            val added = looks.firstOrNull { it.id == BuiltInLooks.RAWR_17U_ID } ?: return looks
            if (read.any { it.id == added.id }) return looks
            val rest = looks - added
            val at = rest.indexOfFirst { it.id == BuiltInLooks.NTRL_ID } + 1
            return rest.take(at) + added + rest.drop(at)
        }

        /** Damaged entries are dropped; a missing built-in comes back (enabled) at the end. */
        fun fromJson(array: JSONArray?): LookLibrary {
            if (array == null) return LookLibrary()
            val read = (0 until array.length()).mapNotNull { i ->
                val j = array.optJSONObject(i) ?: return@mapNotNull null
                val id = j.optString("id").takeIf { it.isNotBlank() } ?: return@mapNotNull null
                val enabled = j.optBoolean("enabled", true)
                BuiltInLooks.byId(id)?.copy(enabled = enabled) ?: run {
                    val name = j.optString("name").trim().ifEmpty { return@mapNotNull null }
                    val look = j.optJSONObject("look")?.let(LookSettings::fromJson) ?: return@mapNotNull null
                    SavedLook(id, name, look, enabled)
                }
            }.distinctBy { it.id }
            val withBuiltIns = placedAfterNtrl(read + BuiltInLooks.all.filter { b -> read.none { it.id == b.id } }, read)
            return LookLibrary(if (withBuiltIns.any { it.enabled }) withBuiltIns else withBuiltIns.map { it.copy(enabled = true) })
        }
    }
}

/** The library look in use, or null before the library has been set up for this install. */
fun SettingsValues.activeSavedLook(): SavedLook? = lookLibrary.byId(activeLookId)

/** The look in use differs from the saved look it came from (a temporary tweak: Save, Save as new or Revert). */
fun SettingsValues.isLookModified(): Boolean {
    val saved = activeSavedLook() ?: return false
    return lookEngineEnabled && effectiveLook() != saved.look
}

/** Writes the tweak into the user's own look it came from (a built-in cannot be saved over). */
fun SettingsValues.savingActiveLook(): SettingsValues =
    activeSavedLook()?.takeUnless { it.builtIn }?.let { copy(lookLibrary = lookLibrary.save(it.id, effectiveLook())) } ?: this

/** Drops the tweak: the look in use is its saved version again. */
fun SettingsValues.revertingLook(): SettingsValues = activeLookId?.let(::selectingLook) ?: this

/** Saves the look in use as a new look of its own and selects it. */
fun SettingsValues.savingLookAsNew(name: String): SettingsValues {
    val look = effectiveLook()
    val id = LookLibrary.newId()
    return copy(lookLibrary = lookLibrary.add(name, look, id), look = look, activeLookId = id)
}

/**
 * Sets the library up for this install once the look engine is in use: the look the user has today lands on the
 * built-in look it equals, else becomes a look of their own ("My Sigmoid") and is selected, so the picture does not
 * change. Settings of an install that never used the look engine are left alone until it is switched on.
 */
fun SettingsValues.withLookLibraryReady(): SettingsValues {
    if (!lookEngineEnabled && look == null) return this
    if (activeSavedLook() != null) return this
    val current = effectiveLook()
    BuiltInLooks.all.firstOrNull { it.look == current }?.let { return copy(look = current, activeLookId = it.id) }
    val id = LookLibrary.newId()
    return copy(
        look = current, lookLibrary = lookLibrary.add(if (current.filmOn) "My film" else "My ${current.tonemap.label}", current, id), activeLookId = id
    )
}

/** Makes [id] the look in use: its settings replace any tweak. */
fun SettingsValues.selectingLook(id: String): SettingsValues {
    val saved = lookLibrary.byId(id) ?: return this
    return copy(look = saved.look, activeLookId = saved.id)
}

/** [newLibrary] with the look in use kept if it is still shown, else the first shown look in use. */
fun SettingsValues.withLookLibrary(newLibrary: LookLibrary): SettingsValues {
    val next = copy(lookLibrary = newLibrary)
    val stillShown = newLibrary.enabled.any { it.id == activeLookId }
    return if (stillShown) next else next.selectingLook(newLibrary.resolve(activeLookId).id)
}

/**
 * A picture the looks are judged on while they are built in Rextone (a DNG the user picked, up to about 12.5 MP). One
 * list serves every look. [id] names the copy the app keeps for it, so the list stays on this phone: it is not part of a
 * shared look file or a backup. An empty list means the built-in chart.
 */
data class LookReference(val id: String, val name: String) {
    companion object {
        const val MAX = 6

        fun tidy(list: List<LookReference>): List<LookReference> =
            list.filter { it.id.isNotBlank() }.distinctBy { it.id }.take(MAX)
    }
}

fun List<LookReference>.toJson(): JSONArray = JSONArray().also { out ->
    forEach { out.put(JSONObject().put("id", it.id).put("name", it.name)) }
}

fun rextoneReferencesFromJson(array: JSONArray?): List<LookReference> {
    if (array == null) return emptyList()
    return LookReference.tidy((0 until array.length()).mapNotNull { i ->
        val o = array.optJSONObject(i) ?: return@mapNotNull null
        LookReference(o.optString("id"), o.optString("name"))
    })
}
