package com.rawr.camera.ui.drawers

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.material3.Icon
import com.rawr.camera.ui.icons.Icons
import com.rawr.camera.ui.icons.outlined.Edit
import com.rawr.camera.ui.icons.outlined.Info
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.OutlinedTextField
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.foundation.relocation.BringIntoViewRequester
import androidx.compose.foundation.relocation.bringIntoViewRequester
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.ui.platform.testTag
import kotlinx.coroutines.delay
import androidx.compose.runtime.withFrameNanos
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.text.TextRange
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.TextFieldValue
import com.rawr.camera.i18n.tr
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.input.KeyboardCapitalization
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import com.rawr.camera.mem.MemApplier
import com.rawr.camera.mem.MemSlot
import com.rawr.camera.mem.MemStore
import com.rawr.camera.model.CaptureMode
import com.rawr.camera.ui.CaptureButton
import com.rawr.camera.ui.CaptureColors
import com.rawr.camera.ui.CaptureTestTags
import com.rawr.camera.ui.CaptureText
import com.rawr.camera.ui.LabelColor
import com.rawr.camera.ui.MutedLabelColor
import com.rawr.camera.ui.SelectionColor
import com.rawr.camera.ui.TileColor
import com.rawr.camera.ui.TileShape

/** What a place is asked before it is lost. */
private enum class MemConfirm { Delete, Replace }

/** Every MEM row (OFF, empty, filled) has the same least height and the same inset at both ends. */
private val RowMinHeight = 56.dp
private val RowInset = 8.dp
private const val NOTE_MS = 5_000L

/** The MEM places, and what puts one on the capture screen. */
internal class MemSession(val store: MemStore, val applier: MemApplier)

/**
 * The MEM drawer page: five saved sets of photo settings. A tap applies a place (or saves the settings in use into an
 * empty one), a hold opens its actions: save here, rename, delete. BACK returns to the settings before a place was
 * applied; RESET goes to auto exposure at EV 0, auto white balance and AF. Photo only.
 *
 * MEM is an idea of iG0Lka_ru; the places and their actions follow Paulo Gonçalves's version in the 17U fork of Rawr.
 */
@Composable
internal fun MemPage(context: DrawerContext) {
    val state = context.state
    val looks = context.renderProfiles
    val rawrAe = context.quick.rawrAeEnabled
    val store = context.mem.store
    val applier = context.mem.applier
    // The store's view, which already holds a change the settings have not handed back yet (as the MEM key reads it).
    val slots = store.slots
    val before by store.before.collectAsState()
    val inUse = MemApplier.inUse(slots, store.mode, state, looks, rawrAe, store.settling)
    val usable = state.captureMode == CaptureMode.Photo && !context.videoLocked
    var actionsFor by remember { mutableStateOf<Int?>(null) }
    var detailsFor by remember { mutableStateOf<Int?>(null) }
    var renaming by remember { mutableStateOf<Int?>(null) }
    var confirming by remember { mutableStateOf<Pair<Int, MemConfirm>?>(null) }
    // What an apply could not do exactly, shown inside that place for a few seconds: no line appears, so nothing moves.
    var note by remember { mutableStateOf<Pair<Int, String>?>(null) }
    LaunchedEffect(note) { if (note != null) { delay(NOTE_MS); note = null } }
    fun place(i: Int, name: String) = "${i + 1}" + name.takeIf { it.isNotBlank() }?.let { " $it" }.orEmpty()
    fun tag(id: String) = CaptureTestTags.panelItem("mem_$id")

    if (!usable) {
        CaptureText("MEM is for photos.", MutedLabelColor, modifier = Modifier.padding(10.dp), maxLines = 2)
    }
    // OFF: no slot in use. It puts back the settings from before the first slot was applied, when there are any.
    QuickTile(
        "mem_off", "Off",
        Modifier.fillMaxWidth().heightIn(min = RowMinHeight).then(if (inUse.index == null) Modifier.border(2.dp, CaptureColors.Accent, TileShape) else Modifier),
        active = inUse.index == null, enabled = usable && before != null,
        detail = before?.exposureLine(state.capabilities)?.let { "${tr("Back to")}: $it" } ?: tr("Camera as you set it")
    ) { applier.off(state, looks, rawrAe) }
    slots.forEachIndexed { index, slot ->
        val active = index == inUse.index
        if (slot == null) {
            // An empty slot is not something to use: saving into it is its own, labelled button.
            Row(
                Modifier.fillMaxWidth().heightIn(min = RowMinHeight).background(TileColor, TileShape)
                    .padding(horizontal = RowInset, vertical = 6.dp).testTag(tag("slot_${index + 1}")),
                verticalAlignment = Alignment.CenterVertically
            ) {
                CaptureText("${index + 1}  ${tr("Empty")}", MutedLabelColor)
                Spacer(Modifier.weight(1f))
                CaptureButton(
                    tag = tag("save_${index + 1}"), description = "Save the settings in use in MEM ${index + 1}",
                    enabled = usable, modifier = Modifier.heightIn(min = 40.dp).background(SelectionColor, TileShape),
                    onClick = { store.save(index, MemSlot.capture(state, looks, rawrAe, "")) }
                ) { CaptureText(tr("Save"), LabelColor, modifier = Modifier.align(Alignment.Center).padding(horizontal = 16.dp)) }
            }
        } else {
            // The two open one at a time: the full settings to read, or the buttons that change the slot.
            val toggleActions = { confirming = null; detailsFor = null; actionsFor = if (actionsFor == index) null else index }
            val toggleDetails = { confirming = null; actionsFor = null; detailsFor = if (detailsFor == index) null else index }
            val lookLabel = looks.options.firstOrNull { it.id.key == slot.lookKey }?.label ?: "—"
            // One card: the slot, and under it, joined to it, its full settings or its buttons.
            Column(
                Modifier.fillMaxWidth().background(if (active) SelectionColor else TileColor, TileShape)
                    .then(if (active) Modifier.border(2.dp, CaptureColors.Accent, TileShape) else Modifier)
            ) {
            CaptureButton(
                tag = tag("slot_${index + 1}"),
                description = "MEM ${index + 1}${slot.name.takeIf { it.isNotBlank() }?.let { " $it" }.orEmpty()}. Tap to apply.",
                enabled = usable, active = active,
                modifier = Modifier.fillMaxWidth().heightIn(min = RowMinHeight),
                onClick = {
                    // The highlighted place is the confirmation; the line speaks only when something was not exact.
                    applier.apply(slot, state, looks, rawrAe)?.let { result ->
                        store.use(index, settling = true)
                        note = if (result.notes.isNotEmpty()) index to result.notes.joinToString(" · ") else null
                    }
                },
                onHold = toggleActions,
                holdLabel = "Save here, rename or delete"
            ) {
                // Two visible buttons: the "i" shows everything stored, the pencil changes the slot (a long press does too).
                CaptureButton(
                    tag = tag("info_${index + 1}"), description = "Show every setting stored in MEM ${index + 1}",
                    enabled = usable, modifier = Modifier.align(Alignment.CenterEnd).padding(end = 44.dp).size(44.dp), onClick = toggleDetails
                ) {
                    Icon(Icons.Outlined.Info, contentDescription = null, tint = MutedLabelColor, modifier = Modifier.align(Alignment.Center).size(20.dp))
                }
                CaptureButton(
                    tag = tag("edit_${index + 1}"), description = "Edit MEM ${index + 1}: save here, rename or delete",
                    enabled = usable, modifier = Modifier.align(Alignment.CenterEnd).size(44.dp), onClick = toggleActions
                ) {
                    Icon(Icons.Outlined.Edit, contentDescription = null, tint = MutedLabelColor, modifier = Modifier.align(Alignment.Center).size(20.dp))
                }
                Column(Modifier.align(Alignment.CenterStart).padding(start = RowInset, end = 92.dp, top = 5.dp, bottom = 5.dp)) {
                    Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        CaptureText("${index + 1}  ${slot.name}".trimEnd(), if (active) CaptureColors.AccentSoft else LabelColor, emphasized = true)
                        if (active && inUse.modified) CaptureText(tr("Modified"), CaptureColors.AccentSoft, size = 10)
                    }
                    val said = note?.takeIf { it.first == index }?.second
                    if (said != null) {
                        CaptureText(said, LabelColor, maxLines = 2, size = 10)
                    } else {
                        CaptureText(slot.exposureLine(state.capabilities), MutedLabelColor, size = 10)
                        CaptureText(slot.restLine(lookLabel), MutedLabelColor, size = 10)
                    }
                }
            }
            if (detailsFor == index) {
                Column(
                    Modifier.fillMaxWidth().padding(horizontal = RowInset).padding(bottom = 8.dp).testTag(tag("details_${index + 1}")),
                    verticalArrangement = Arrangement.spacedBy(3.dp)
                ) {
                    Box(Modifier.fillMaxWidth().height(1.dp).background(MutedLabelColor.copy(alpha = .25f)))
                    Spacer(Modifier.height(4.dp))
                    slot.details(state.capabilities, lookLabel).forEach { (name, value) ->
                        Row(Modifier.fillMaxWidth()) {
                            CaptureText(name, MutedLabelColor, modifier = Modifier.width(120.dp), size = 11, textAlign = TextAlign.Start)
                            CaptureText(value, LabelColor, modifier = Modifier.weight(1f), maxLines = 2, size = 11, textAlign = TextAlign.Start)
                        }
                    }
                }
            }
            if (actionsFor == index) {
                val ask = confirming?.takeIf { it.first == index }?.second
                // The drawer is short: scroll the actions into view when they open, or change to a question.
                val reveal = remember { BringIntoViewRequester() }
                LaunchedEffect(ask) { withFrameNanos { }; reveal.bringIntoView() }
                Column(
                    Modifier.bringIntoViewRequester(reveal).padding(start = 6.dp, end = 6.dp, bottom = 6.dp),
                    verticalArrangement = Arrangement.spacedBy(6.dp)
                ) {
                if (ask != null) {
                    CaptureText(
                        tr(if (ask == MemConfirm.Delete) "Delete this slot?" else "Replace this slot with the settings in use?"),
                        LabelColor, modifier = Modifier.padding(horizontal = 4.dp), maxLines = 2, size = 11
                    )
                    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                        QuickTile("mem_confirm_cancel", "Cancel", Modifier.weight(1f)) { confirming = null }
                        QuickTile("mem_confirm_yes", if (ask == MemConfirm.Delete) "Delete" else "Replace", Modifier.weight(1f)) {
                            if (ask == MemConfirm.Delete) {
                                store.delete(index)
                            } else {
                                store.save(index, MemSlot.capture(state, looks, rawrAe, ""))
                            }
                            confirming = null; actionsFor = null
                        }
                    }
                } else {
                    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                        QuickTile("mem_save_here", "Save here", Modifier.weight(1f)) { confirming = index to MemConfirm.Replace }
                        QuickTile("mem_rename", "Rename", Modifier.weight(1f)) { renaming = index }
                        QuickTile("mem_delete", "Delete", Modifier.weight(1f)) { confirming = index to MemConfirm.Delete }
                    }
                }
                }
            }
            }
        }
    }
    renaming?.let { index ->
        MemNameDialog(
            index = index, initial = slots.getOrNull(index)?.name.orEmpty(),
            onDismiss = { renaming = null },
            onConfirm = { store.rename(index, it); renaming = null; actionsFor = null }
        )
    }
}

/**
 * Asks for a place's name. A dialog, not a field in the drawer, so the keyboard never covers it: the field takes focus
 * at once, the keyboard's Done saves, and the name stops at [MemSlot.NAME_MAX] letters with its count shown. An empty
 * name is allowed; the place is then shown by its number.
 */
@Composable
private fun MemNameDialog(index: Int, initial: String, onDismiss: () -> Unit, onConfirm: (String) -> Unit) {
    var name by remember { mutableStateOf(TextFieldValue(initial, TextRange(initial.length))) }
    val focus = remember { FocusRequester() }
    // The field is in the dialog, which composes a frame after this: ask for focus once it is there.
    LaunchedEffect(Unit) {
        withFrameNanos { }
        runCatching { focus.requestFocus() }
    }
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(tr("Name MEM") + " ${index + 1}") },
        text = {
            OutlinedTextField(
                value = name,
                onValueChange = { v ->
                    val clean = MemSlot.cleanName(v.text)
                    // Only a change of the text drops the keyboard's composition; typing that fits keeps it.
                    name = if (clean == v.text) v else TextFieldValue(clean, TextRange(minOf(v.selection.end, clean.length)))
                },
                singleLine = true,
                supportingText = { Text("${name.text.length}/${MemSlot.NAME_MAX}") },
                keyboardOptions = KeyboardOptions(capitalization = KeyboardCapitalization.Characters, imeAction = ImeAction.Done),
                keyboardActions = KeyboardActions(onDone = { onConfirm(name.text) }),
                modifier = Modifier.focusRequester(focus)
            )
        },
        confirmButton = { TextButton(onClick = { onConfirm(name.text) }) { Text(tr("Save")) } },
        dismissButton = { TextButton(onClick = onDismiss) { Text(tr("Cancel")) } }
    )
}
