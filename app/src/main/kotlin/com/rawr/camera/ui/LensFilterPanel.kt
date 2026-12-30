package com.rawr.camera.ui

import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import com.rawr.camera.architecture.CaptureDispatch
import com.rawr.camera.architecture.SelectLens
import com.rawr.camera.model.CaptureUiState
import com.rawr.camera.model.LensCapability
import com.rawr.camera.model.LensFilter
import com.rawr.camera.model.TeleOpticalZoom

/** The phone has lenses to filter: at full resolution, or with dual gain. */
internal fun hasLensFilter(state: CaptureUiState): Boolean =
    TeleOpticalZoom.visibleLenses(state.capabilities.lenses).any { LensFilter.FullRes.holds(it) || LensFilter.Dg.holds(it) }

/**
 * Rawr 17U fork (Paulo, Dec 28): the lens filter a swipe down on the rest of the picture opens: which variants the button of
 * the lens in use holds, and with FULLRES a row of them. Each lens keeps its own; FULLRES ALL and DG ALL set every lens.
 */
@Composable
internal fun LensFilterPanel(
    state: CaptureUiState, dispatch: CaptureDispatch, locked: Boolean, onClose: () -> Unit, modifier: Modifier = Modifier
) {
    val context = LocalContext.current
    remember { LensFilterStore.load(context) }
    val lenses = TeleOpticalZoom.visibleLenses(state.capabilities.lenses)
    val inUse = lenses.firstOrNull { it.id == state.selectedLensId }
    val key = inUse?.barGroup.orEmpty()
    val groups = lenses.groupBy { it.barGroup }
    val members = groups[key].orEmpty()
    val now = LensFilterStore.filters
    val lit = LensFilter.lit(now, groups, key)

    fun pick(filter: LensFilter) {
        val next = LensFilter.afterTap(now, groups, key, filter)
        // Picked, it closes; FULLRES with more than one to pick from waits for that (Paulo, Dec 28).
        if (next[key] != LensFilter.FullRes || members.count(LensFilter.FullRes::holds) < 2) onClose()
        if (next == now) return
        LensFilterStore.set(context, next)
        // The lens in use moves to the variant its new filter goes to; an in-sensor zoom and the like stay.
        if (next[key] == now[key] || members.isEmpty()) return
        val target = LensFilterStore.shown(context, key, members, "")
        if (target.id != state.selectedLensId) dispatch(SelectLens(target.id))
    }

    val touches = remember { PanelTouches() }
    ClosesByItself(touches, onClose)
    // Without the filters and every lens on its plain variant; the lens in use keeps its place, an in-sensor zoom too.
    fun allPlain() {
        onClose()
        LensFilterStore.allPlain(context, groups)
        val target = LensFilter.plain(members)
        if (target != null && target.id != state.selectedLensId) dispatch(SelectLens(target.id))
    }

    PanelSurface("lens_filter", onClose, modifier.countsTouches(touches)) {
        PanelRow(LensFilter.entries.map { f ->
            val able = f == LensFilter.All || (if (f.everyLens) lenses else members).any(f::holds)
            PanelItem(f.label, "", f == lit, "lens_filter_${f.name}", help(f), "Lens filter ${f.label}", enabled = !locked && able) { pick(f) }
        } + PanelItem("", "", false, "lens_filter_plain", HELP_ALL_NORMAL, "Every lens back to Normal", enabled = !locked, symbol = ResetSymbol) { allPlain() },
            byName = true)
        val variants = if (lit.fullRes) members.filter(lit::holds) else emptyList()
        if (variants.size > 1) PanelRow(variants.map { v ->
            val name = splitLensName(TeleOpticalZoom.displayName(v, state.teleZoomMm)).second.ifBlank { v.displayName }
            PanelItem(name, "", v.id == state.selectedLensId, "lens_filter_variant_${v.id}", KeyHelp.variant(v.displayName),
                "Lens ${v.displayName}", enabled = !locked) {
                onClose()
                if (v.id != state.selectedLensId) dispatch(SelectLens(v.id))
            }
        })
    }
}

private const val HELP_ALL_NORMAL =
    "Reset: every lens back to Normal, without FULLRES or DG. From there the zoom goes into the in-sensor zoom by itself."

private fun help(f: LensFilter): String = when (f) {
    LensFilter.All -> "ALL: this lens's button holds all its variants."
    LensFilter.FullRes -> "FULLRES: this lens only, on its full-resolution variants. The other lenses stay as they are. A tap on it again goes back to ALL."
    LensFilter.FullResAll -> "FULLRES ALL: every lens on full resolution, each on the variant last used. A tap on it again puts them all back."
    LensFilter.Dg -> "DG: this lens only, on dual gain, for cleaner shadows. The other lenses stay as they are. A tap on it again goes back to ALL."
    LensFilter.DgAll -> "DG ALL: every lens on dual gain, so the zoom goes from one to the next without leaving it. A tap on it again puts them all back."
}
