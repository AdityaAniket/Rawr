package com.rawr.camera.ui

import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.tween
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.lazy.LazyListState
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.onClick
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.dp
import com.rawr.camera.i18n.tr
import com.rawr.camera.model.FilmSimQuickState
import com.rawr.camera.settings.model.FilmFactoryPresets
import com.rawr.camera.settings.model.FilmSimLook
import com.rawr.camera.settings.model.FilmStocks

private val FilmKinds = listOf(FilmSheetTab.Presets, FilmSheetTab.Negative, FilmSheetTab.Cinema, FilmSheetTab.Slide, FilmSheetTab.Bw)
private val FilmEffects = listOf(FilmSheetTab.Paper, FilmSheetTab.Model, FilmSheetTab.Filter, FilmSheetTab.Grain, FilmSheetTab.Halation)

/** What an effect's key shows: the card in use, or its amount where that is none of the cards'. */
internal fun filmEffectValue(tab: FilmSheetTab, quick: FilmSimQuickState, cards: List<FilmCard> = cardsFor(tab, quick)): String {
    cards.firstOrNull { it.selected }?.let {
        // A model's name to its key's width: HANATOS, and only the older Hanatos with its year.
        val name = it.name.uppercase()
        return when {
            tab != FilmSheetTab.Model -> name
            name == "HANATOS 2025" -> "HANATOS 25"
            else -> name.substringBefore(" 20")
        }
    }
    val amount = when (tab) {
        FilmSheetTab.Grain -> quick.params["GrainAmount"]
        FilmSheetTab.Halation -> quick.params["HalationAmount"]
        else -> null
    }
    return amount?.displayValue ?: "\u2014"
}

/**
 * Rawr 17U fork (Paulo, Dec 28): FILM on the dock's screens, as LOOK's panel: the kinds of film, the films of one by their
 * whole name, the paper and the effects with what each is on (a tap opens its choices in their row), and the exposures.
 * A finger held on a film or a choice still shows it on the picture (FilmStockSheet.kt, which Classic keeps).
 */
@Composable
internal fun FilmPanel(
    quick: FilmSimQuickState,
    onClose: () -> Unit,
    onSelectPreset: (String) -> Unit,
    onApply: (LookEdit) -> Unit,
    onHold: (HeldLook?) -> Unit,
    onScrub: (String, Float) -> Unit,
    onDiscrete: (String, Int) -> Unit,
    onFlag: (String, Boolean) -> Unit,
    onImportPhoto: (() -> Unit)?,
    onLooks: (() -> Unit)?,
    modifier: Modifier = Modifier
) {
    val showHelp = rememberControlHelp()
    val film = quick.discretes["Film"]?.selectedIndex ?: -1
    val noPaper = film in FilmStocks.positiveFilmIndices
    val inUse = filmSheetTabOf(film)
    var kind by remember { mutableStateOf(inUse) }
    var effect by remember { mutableStateOf<FilmSheetTab?>(null) }  // its choices take the effects' row
    if (effect == FilmSheetTab.Paper && noPaper) effect = null
    var allParams by remember { mutableStateOf(false) }
    val nav = remember { ParamsNav() }
    val hand = remember { TuneHand() }
    var holding by remember { mutableStateOf(false) }
    val panelAlpha by animateFloatAsState(if (holding) 0f else 1f, tween(120), label = "filmPanelAlpha")
    // A hold cut short (the panel closed meanwhile) leaves no names over the picture and ends the comparison.
    val endHold by rememberUpdatedState(onHold)
    DisposableEffect(Unit) {
        onDispose { if (FilmCompareOverlayState.hold != null) { FilmCompareOverlayState.hold = null; endHold(null) } }
    }
    fun hold(tab: FilmSheetTab, cards: List<FilmCard>, card: FilmCard, down: Boolean) {
        val mode = when (tab) {
            FilmSheetTab.Grain -> FilmCompareMode.LOUPE
            FilmSheetTab.Halation -> FilmCompareMode.FULL
            else -> FilmCompareMode.SPLIT
        }
        holding = down
        FilmCompareOverlayState.hold = if (down) FilmCompareHold(
            current = cards.firstOrNull { it.selected }?.name ?: FilmStocks.films.getOrNull(film) ?: "In use",
            held = card.name, mode = mode) else null
        onHold(if (down) HeldLook(card.edit, mode) else null)
    }

    // RESET: the preset in use as saved, or Rawr's own film look; the look it replaced is kept for 5 seconds (UNDO).
    val target = quick.selectedPresetId?.let { quick.presetLooks[it] } ?: FilmFactoryPresets.baseLook
    var undo by remember { mutableStateOf<FilmSimLook?>(null) }
    LaunchedEffect(undo) { if (undo != null) { kotlinx.coroutines.delay(5_000); undo = null } }
    val reset = PanelItem(if (undo != null) "UNDO" else "RESET", "", undo != null, "film_sheet_reset",
        "Reset: the film back to its preset as saved, or to Rawr's own film look. UNDO brings the changes back for 5 seconds.",
        if (undo != null) "Undo the reset" else "Reset the film look") {
        val before = undo
        if (before != null) { onApply { before }; undo = null }
        else onApply { now -> if (now != target) undo = now; target }
    }

    fun value(key: String, name: String, live: Boolean = true) = quick.params[key]?.let { p ->
        p.tuneItem(name, filmValueHelp(key) ?: name, live) { onScrub(key, it) }
    }
    val edits = ParamEdits(onScrub, onDiscrete, onFlag, help = ::filmValueHelp)
    val values: List<Any> = if (allParams) paramItems(quick, nav, merged = false, edits)
        else listOfNotNull(value("FilmExposureEv", "FILM EV"), value("FilmPushPullStops", "PUSH"), value("PrintExposureEv", "PRINT EV", live = !quick.scanned))

    ValuePanel("film_panel", hand, values.filterIsInstance<TuneItem>(), onClose, modifier.alpha(panelAlpha)) {
        if (allParams) {
            ParamsRows(quick, nav, merged = false, values, hand) { allParams = false }
            return@ValuePanel
        }
        PanelRow(listOfNotNull(onLooks?.let { looks ->
            PanelItem("\u2039 " + tr("LOOKS"), "", false, "film_sheet_looks", "Looks: the look library, to pick another look.", "Looks", onTap = looks)
        }) + FilmKinds.map { t ->
            PanelItem(t.label, "", t == kind, "film_sheet_tab:${t.name}", filmTabHelp(t), if (t == inUse) "${t.label}, holds the film in use" else t.label,
                dot = t == inUse) { kind = t }
        })
        key(kind) {
            val cards = cardsFor(kind, quick)
            FilmCardRow(cards, { c -> c.presetId?.let(onSelectPreset) ?: onApply(c.edit) }, { c, down -> hold(kind, cards, c, down) },
                last = if (kind == FilmSheetTab.Presets && onImportPhoto != null) PanelItem("FROM PHOTO", "", false, "film_sheet_import_photo",
                    "From photo: pick a JPEG or DNG taken with Rawr. Its film look is saved as a new preset and put in use.",
                    "Import a film look from a photo", onTap = onImportPhoto) else null)
        }
        val open = effect
        if (open != null) key(open) {
            val cards = cardsFor(open, quick)
            // It stays open after a pick: a filter and then its strength, or one against the other.
            FilmCardRow(cards, { c -> onApply(c.edit) }, { c, down -> hold(open, cards, c, down) },
                first = PanelItem("\u2039", open.label, false, "film_effect_back", filmTabHelp(open), "Back") { effect = null })
        } else PanelRow(FilmEffects.map { t ->
            val shown = if (t == FilmSheetTab.Paper && noPaper) "\u2014" else filmEffectValue(t, quick)
            val on = when (t) {
                FilmSheetTab.Filter -> quick.flags["CameraDiffusionEnabled"]?.enabled == true
                FilmSheetTab.Grain -> quick.flags["GrainEnabled"]?.enabled == true
                FilmSheetTab.Halation -> quick.flags["HalationEnabled"]?.enabled == true
                else -> false
            }
            val why = when {
                t == FilmSheetTab.Paper && noPaper -> filmTabHelp(FilmSheetTab.Slide)
                t == FilmSheetTab.Halation && FilmVideoLimits.video -> FilmVideoLimits.HALATION_NOTE
                else -> null
            }
            PanelItem(t.label, shown, on && why == null, "film_effect_${t.name}", filmTabHelp(t), "${t.label} $shown. Tap to choose.", dim = why != null) {
                if (why != null) showHelp(why) else effect = t
            }
        })
        ValueRow(values + listOf(
            PanelItem("ALL PARAMS", "", false, "film_sheet_all_params",
                "All params: every film parameter, by section. Sections whose switch is off show OFF.", "All film parameters") { allParams = true },
            reset), hand)
    }
}

/** A film value's explanation, with the way it is set here. */
private fun filmValueHelp(key: String): String? =
    filmSheetSettingHelp(key)?.let { if (". Drag up/down" in it) it.substringBefore(". Drag up/down") + "." + LOOK_VALUE_TAIL else it }

/** Films or choices as keys of the panel, as wide as their names: a tap uses one, a finger held shows it on the picture. */
@Composable
private fun FilmCardRow(
    cards: List<FilmCard>, onTap: (FilmCard) -> Unit, onHold: (FilmCard, Boolean) -> Unit, first: PanelItem? = null, last: PanelItem? = null
) {
    val state = remember { LazyListState((cards.indexOfFirst { it.selected } - 1).coerceAtLeast(0)) }
    Row(Modifier.fillMaxWidth().height(PanelKeyHeight)) {
        if (first != null) PanelKey(first, Modifier.width(74.dp))
        LazyRow(Modifier.weight(1f).fillMaxHeight(), state = state) {
            items(cards.size, key = { cards[it].key }) { i -> FilmCardKey(cards[i], { onTap(cards[i]) }, { onHold(cards[i], it) }) }
            if (last != null) item(key = last.tag) { PanelKey(last, Modifier.widthIn(min = 96.dp), wide = true) }
        }
    }
}

@Composable
private fun FilmCardKey(card: FilmCard, onTap: () -> Unit, onHold: (Boolean) -> Unit) {
    val haptics = LocalCaptureHaptics.current
    val tap by rememberUpdatedState(onTap)
    val hold by rememberUpdatedState(onHold)
    Box(
        Modifier.fillMaxHeight().widthIn(min = 96.dp).dockCell(card.selected)
            .pointerInput(card.key) {
                var held = false
                detectTapGestures(
                    onPress = {
                        held = false
                        tryAwaitRelease()
                        if (held) { held = false; hold(false) }
                    },
                    onLongPress = { held = true; haptics.longPress(); hold(true) },
                    onTap = { haptics.selection(); tap() }
                )
            }
            .semantics {
                contentDescription = card.name + (if (card.selected) ", " + tr("In use") else "") + ". " + tr("Tap to use, hold to preview.")
                onClick { tap(); true }
            }
            .testTag("film_card:${card.key}"),
        contentAlignment = Alignment.Center
    ) { PanelFace(card.top, card.name, card.selected, Modifier.padding(horizontal = 6.dp)) }
}
