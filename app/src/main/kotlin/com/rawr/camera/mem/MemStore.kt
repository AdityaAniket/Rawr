package com.rawr.camera.mem

import android.content.Context
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow

/** Where MEM keeps the text that belongs to this phone only: one string per key. */
interface MemStorage {
    fun read(key: String): String?
    fun write(key: String, value: String?)
}

internal class PrefsMemStorage(context: Context) : MemStorage {
    private val prefs = context.applicationContext.getSharedPreferences("rawr_mem_slots", Context.MODE_PRIVATE)
    override fun read(key: String): String? = prefs.getString(key, null)
    override fun write(key: String, value: String?) {
        prefs.edit().apply { if (value == null) remove(key) else putString(key, value) }.apply()
    }
}

/** Which MEM position the user is in: not told yet (read it from the settings), OFF, or a slot, even once modified. */
sealed interface MemMode {
    object Unknown : MemMode
    object Off : MemMode
    data class Slot(val index: Int) : MemMode
}

/**
 * The five MEM places and the settings BACK returns to.
 *
 * The places are part of the settings, so they travel in a backup: [source] gives the ones now saved and [commit]
 * stores a changed list. BACK's settings are this phone's and short-lived, so they stay in [storage].
 */
class MemStore(
    private val source: () -> List<MemSlot?>,
    private val commit: (List<MemSlot?>) -> Unit,
    private val storage: MemStorage
) {
    private val mutableBefore = MutableStateFlow(storage.read(BEFORE)?.let(MemSlot::fromJson))

    // Changes just committed, until the settings hand them back: every list the settings may still show on the way
    // (those held when the changes were made, and the ones in between), and the latest list the changes left. While
    // the settings show any of the first, the latest is the truth, so quick changes in a row (save, rename, delete)
    // never lose an earlier one; once the settings show anything else (a restored backup), they are. Reading never writes.
    private var pending by mutableStateOf<Pair<Set<List<MemSlot?>>, List<MemSlot?>>?>(null)

    /** Always [COUNT] places; an empty one is null. */
    val slots: List<MemSlot?>
        get() {
            val saved = source()
            val change = pending
            val list = if (change != null && (saved == change.second || saved in change.first)) change.second else saved
            return List(COUNT) { list.getOrNull(it) }
        }

    /** The settings in use before the first place was applied, for BACK; null when there is nothing to go back to. */
    val before: StateFlow<MemSlot?> get() = mutableBefore

    /**
     * Where the user put MEM last: in a slot (it stays there when settings change, until OFF or another slot), or
     * OFF. [MemMode.Unknown] after a restart: then the slot matching the settings, if any, is shown.
     */
    var mode: MemMode by mutableStateOf(MemMode.Unknown)
        private set

    /**
     * True from tapping a slot until the camera shows its settings (or a moment passes): the settings change a little
     * after the tap, and until then they must not read as modified.
     */
    var settling by mutableStateOf(false)
        private set

    fun use(index: Int, settling: Boolean = false) {
        mode = MemMode.Slot(index)
        this.settling = settling
    }

    fun settled() { settling = false }

    fun setOff() {
        mode = MemMode.Off
        settling = false
    }

    /** Saves [slot] in place [index]; one with no name keeps the name the place had. */
    fun save(index: Int, slot: MemSlot) {
        val kept = slots.getOrNull(index)?.name.orEmpty()
        put(index, if (slot.name.isBlank() && kept.isNotBlank()) slot.copy(name = kept) else slot)
        use(index) // the settings in use are what it now holds
    }

    fun rename(index: Int, name: String) {
        val slot = slots.getOrNull(index) ?: return
        put(index, slot.copy(name = MemSlot.capName(name.trim())))
    }

    fun delete(index: Int) {
        put(index, null)
        if (mode == MemMode.Slot(index)) mode = MemMode.Unknown
    }

    /** Keeps [slot] as the settings BACK returns to, in place of any kept before. */
    fun rememberBefore(slot: MemSlot) = setBefore(slot)

    fun clearBefore() = setBefore(null)

    private fun put(index: Int, slot: MemSlot?) {
        if (index !in 0 until COUNT) return
        val before = slots
        if (before[index] == slot) return // nothing changed
        val after = before.toMutableList().also { it[index] = slot }
        commitList(after)
    }

    private fun commitList(list: List<MemSlot?>) {
        val saved = source()
        val last = pending
        // Once the settings have caught up with the last change, the older lists are no longer in flight.
        val inFlight: Set<List<MemSlot?>> = if (last == null || saved == last.second) emptySet() else last.first + setOf(last.second)
        pending = (inFlight + setOf(saved)) to list
        commit(list)
    }

    private fun setBefore(slot: MemSlot?) {
        mutableBefore.value = slot
        storage.write(BEFORE, slot?.toJson())
    }

    companion object {
        const val COUNT = 5
        private const val BEFORE = "before"
    }
}
