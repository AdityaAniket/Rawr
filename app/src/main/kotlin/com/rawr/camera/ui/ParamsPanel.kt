package com.rawr.camera.ui

import androidx.compose.foundation.ScrollState
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.verticalScroll
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import com.rawr.camera.i18n.tr
import com.rawr.camera.model.FilmSectionGates
import com.rawr.camera.model.FilmSimQuickParam
import com.rawr.camera.model.FilmSimQuickSection
import com.rawr.camera.model.FilmSimQuickState
import com.rawr.camera.model.FilmStripItem
import com.rawr.camera.model.formatFilmStripValue

/*
 * Rawr 17U fork (Paulo, Dec 28): every parameter of a look on the dock's panels - AgX's ADV and the film's ALL PARAMS: the
 * sections in a row with the way back, and under them all the values of the one open, as LOOK's.
 */

/** Which section is open, and where its values are scrolled to. */
internal class ParamsNav {
    private var sectionKey by mutableStateOf<String?>(null)
    private var subKey by mutableStateOf<String?>(null)
    /** The key whose choices are open. */
    val list = SheetList()
    var listKey by mutableStateOf<String?>(null)
    var scroll by mutableStateOf(ScrollState(0))
        private set

    fun section(quick: FilmSimQuickState): FilmSimQuickSection? =
        quick.sections.firstOrNull { it.key == sectionKey } ?: quick.sections.firstOrNull()

    fun sub(section: FilmSimQuickSection) = section.subsections.firstOrNull { it.key == subKey } ?: section.subsections.firstOrNull()

    fun open(section: String, sub: String? = null) {
        sectionKey = section
        subKey = sub
        closeList()
        scroll = ScrollState(0)
    }

    fun closeList() { list.open = null; listKey = null }
}

internal class ParamEdits(
    val scrub: (String, Float) -> Unit,
    val discrete: (String, Int) -> Unit = { _, _ -> },
    val flag: (String, Boolean) -> Unit = { _, _ -> },
    val help: (String) -> String? = { null },
    /** The whole name of a value whose own is an abbreviation. */
    val name: (String) -> String? = { null }
)

internal fun FilmSimQuickParam.tuneItem(label: String, help: String, live: Boolean = true, set: (Float) -> Unit) =
    TuneItem("look_value_$key", label, displayValue, help, true,
        TuneScale(value, defaultValue, minimum, maximum, step, {
            formatFilmStripValue(it * displayScale, minimum * displayScale, displayDecimals) + unit
        }, set), dim = !live)

/** The film is scanned and not printed (PROCESS, as a slide film is by default): the print's values do nothing. */
internal val FilmSimQuickState.scanned: Boolean get() = discretes["Process"]?.selectedIndex == 1

/** The open section's values; [merged]: its groups together, with no row to pick between them. */
internal fun paramItems(quick: FilmSimQuickState, nav: ParamsNav, merged: Boolean, edits: ParamEdits): List<Any> {
    val section = nav.section(quick) ?: return emptyList()
    val subs = if (merged) section.subsections else listOfNotNull(nav.sub(section))
    return subs.flatMap { sub -> buildList {
        // The couplers have no switch of their own: an amount over 0 is on.
        if (section.key == "dir" && sub.key == "couplers") {
            val on = (quick.params["DirCouplersAmount"]?.value ?: 0f) > 0f
            add(PanelItem("DIR", onOff(on), on, "look_value_DirEnabled", "DIR couplers, on or off.", "DIR ${onOff(on)}") {
                edits.scrub("DirCouplersAmount", if (on) 0f else 1f)
            })
        }
        sub.items.forEach { item ->
            fun live(key: String) = merged || !(section.key == "print" && quick.scanned) && FilmSectionGates.isLive(quick, section.key, sub.key, key)
            when (item) {
                is FilmStripItem.Numeric -> quick.params[item.key]?.let { p ->
                    add(p.tuneItem(edits.name(p.key) ?: p.shortLabel, edits.help(p.key) ?: p.shortLabel, live(p.key)) { edits.scrub(p.key, it) })
                }
                is FilmStripItem.Flag -> quick.flags[item.key]?.let { f ->
                    add(PanelItem(f.shortLabel, onOff(f.enabled), f.enabled, "look_value_${f.key}", edits.help(f.key) ?: f.shortLabel,
                        "${f.shortLabel} ${onOff(f.enabled)}", dim = !live(f.key)) { edits.flag(f.key, !f.enabled) })
                }
                is FilmStripItem.Discrete -> quick.discretes[item.key]?.let { d ->
                    val help = edits.help(d.key) ?: d.shortLabel
                    add(PanelItem(d.shortLabel, d.displayValue, false, "look_value_${d.key}", help, "${d.shortLabel} ${d.displayValue}. Tap to choose.",
                        dim = !live(d.key)) {
                        nav.listKey = d.key
                        nav.list.open = SheetList.Open(d.shortLabel, help) {
                            d.options.mapIndexed { i, o -> ChoiceItem(o, "", i == d.selectedIndex, "look_choice_${d.key}_$i") { edits.discrete(d.key, i) } }
                        }
                    })
                }
            }
        }
    } }
}

private fun onOff(on: Boolean) = if (on) "ON" else "OFF"

@Composable
internal fun ParamsRows(quick: FilmSimQuickState, nav: ParamsNav, merged: Boolean, items: List<Any>, hand: TuneHand, onBack: () -> Unit) {
    val section = nav.section(quick) ?: return
    val back = PanelItem("\u2039 " + tr("BACK"), "", false, "params_back", "Back to the main values.", "Back", onTap = onBack)
    val sections = quick.sections.map { s ->
        val off = !merged && FilmSectionGates.isOff(quick, s.key)
        PanelItem(s.label, "", s.key == section.key, "params_section_${s.key}",
            if (off) "This section is switched off; its values do nothing until it is on." else "The values of this section.",
            "Section ${s.label}", dim = off && s.key != section.key) { nav.open(s.key) }
    }
    if (sections.size <= 4) PanelRow(listOf(back) + sections) else PanelScrollRow(sections, back)
    if (!merged && section.subsections.size > 1) {
        val open = nav.sub(section)
        val subs = section.subsections.map { s ->
            PanelItem(s.label, "", s.key == open?.key, "params_sub_${s.key}", "The values of this section.", "Group ${s.label}") { nav.open(section.key, s.key) }
        }
        androidx.compose.runtime.key(section.key) { if (subs.size <= 4) PanelRow(subs) else PanelScrollRow(subs) }
    }
    // Up to three rows show; the few sections with more scroll.
    Column(Modifier.fillMaxWidth().heightIn(max = PanelValueHeight * 3.4f).verticalScroll(nav.scroll)) {
        items.chunked(5).forEach { line ->
            val open = nav.list.open?.takeIf { line.any { i -> i is PanelItem && i.tag == "look_value_${nav.listKey}" } }
            if (open == null) ValueRow(line, hand, across = 5)
            else Box(Modifier.fillMaxWidth().padding(vertical = 3.dp)) {
                PanelScrollRow(open.items().map { c -> PanelItem(c.value, "", c.selected, c.tag, open.help, c.value) { c.pick() } },
                    PanelItem("\u2039", open.title, false, "params_list_back", open.help, "Back", onTap = nav::closeList))
            }
        }
    }
}
