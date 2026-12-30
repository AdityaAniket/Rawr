package com.rawr.camera.ui

import android.content.Context
import android.content.SharedPreferences
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import com.rawr.camera.model.LensCapability
import com.rawr.camera.model.LensFilter

/**
 * Rawr 17U fork: each lens's filter (LensFilter) and the variant it was left on in it, kept across launches with the lens
 * bar's other memory. Read by the lens bar, the zoom dial and the lens keys of a grip.
 */
internal object LensFilterStore {
    private const val PREFS = "rawr_lens_groups"
    private const val KEY = "filter:"
    private var loaded = false
    private var opened = false
    /** As set in the panel, on whichever screen. */
    var saved by mutableStateOf<Map<String, LensFilter>>(emptyMap())
        private set

    /**
     * The filters in effect: only on the screens with the panel that sets them (Studio, Minimal). Classic and
     * Original show every variant: a filter left on hid the others there, with nothing on screen to take it off.
     */
    val filters: Map<String, LensFilter> get() = if (DockLayout.on) saved else emptyMap()

    fun prefs(context: Context): SharedPreferences = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)

    fun load(context: Context) {
        if (loaded) return
        loaded = true
        saved = prefs(context).all.filterKeys { it.startsWith(KEY) }
            .map { (k, v) -> k.removePrefix(KEY) to LensFilter.of(v as? String) }.filter { it.second != LensFilter.All }.toMap()
    }

    /** Lenses reset in Settings: every button as it came. */
    fun clear(context: Context) {
        prefs(context).edit().clear().apply()
        saved = emptyMap()
    }

    fun filterOf(key: String): LensFilter = filters[key] ?: LensFilter.All

    fun set(context: Context, next: Map<String, LensFilter>) {
        val edit = prefs(context).edit()
        (saved.keys - next.keys).forEach { edit.remove(KEY + it) }
        next.forEach { (k, f) -> edit.putString(KEY + k, f.name) }
        edit.apply()
        saved = next
    }

    /** Every button with no filter and on its plain lens; those without one stay (Paulo, Dec 28: from dual gain to the zoom's own ISZ). */
    fun allPlain(context: Context, groups: Map<String, List<LensCapability>>) {
        set(context, emptyMap())
        val edit = prefs(context).edit()
        groups.forEach { (key, members) -> LensFilter.plain(members)?.let { edit.putString(memoryKey(key, LensFilter.All), it.id) } }
        edit.apply()
    }

    private fun memoryKey(key: String, filter: LensFilter) = if (filter.memory.isEmpty()) key else "${filter.memory}:$key"

    /** [key]: the lenses' own button ([LensCapability.barGroup]), also with the bar showing every variant. */
    fun shown(context: Context, key: String, members: List<LensCapability>, selectedId: String): LensCapability {
        load(context)
        val filter = filterOf(key)
        return LensFilter.shown(members, selectedId, filter, prefs(context).getString(memoryKey(key, filter), null))
    }

    /**
     * The lens [lens] is in use, however it was picked: its button remembers it, and drops a filter that does not hold it -
     * but not when a change between Photo and Video brought it back, nor for the lens Rawr opens on.
     */
    fun used(context: Context, lens: LensCapability) {
        load(context)
        if (!opened && LensFilter.broughtBack == null) LensFilter.broughtBack = lens.id
        opened = true
        val broughtBack = LensFilter.broughtBack == lens.id
        if (!broughtBack) LensFilter.broughtBack = null
        val key = lens.barGroup
        val filter = filterOf(key)
        // An in-sensor zoom is left again for the lens it came from, in the filter that one had.
        if (filter != LensFilter.All && LensFilter.isIsz(lens.id)) return
        if (!filter.holds(lens)) {
            if (broughtBack) return
            set(context, filters - key)
            prefs(context).edit().putString(key, lens.id).apply()
        } else prefs(context).edit().putString(memoryKey(key, filter), lens.id).apply()
    }
}
