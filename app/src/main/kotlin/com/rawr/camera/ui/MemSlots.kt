package com.rawr.camera.ui

import com.rawr.camera.i18n.tr

import android.content.Context
import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.KeyboardCapitalization
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.rawr.camera.architecture.CaptureDispatch
import com.rawr.camera.architecture.SetExposureCandidate
import com.rawr.camera.architecture.SetExposureMode
import com.rawr.camera.architecture.SetFocusMode
import com.rawr.camera.architecture.SetWhiteBalanceMode
import com.rawr.camera.model.CaptureUiState
import com.rawr.camera.model.ExposureMode
import com.rawr.camera.model.ExposureParameter
import com.rawr.camera.model.FocusMode
import com.rawr.camera.model.RenderProfileQuickState
import com.rawr.camera.model.RenderProfileSelection
import com.rawr.camera.model.WhiteBalanceMode
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import com.rawr.camera.mem.MemApplier
import com.rawr.camera.mem.MemSlot
import com.rawr.camera.mem.MemStore
import com.rawr.camera.ui.drawers.MemSession

/**
 * Rawr 17U fork: MEM, saved sets of photo settings (an idea of iG0Lka_ru (Telegram), Dec 8: like a camera's custom
 * modes). The MEM key (row above the picture, off until shown with EDIT's "+") opens a list of 5 places; each line
 * shows all it holds. A tap applies one to the lens in use, a long press on an empty one saves the settings in use, on a
 * used one opens Save here / Rename / Delete. BACK (also a long press on the MEM key; iG0Lka_ru, Dec 9) returns to
 * the settings in use before the first place was applied; RESET (Paulo, Dec 9) sets auto exposure at EV 0, auto white
 * balance and AF, leaving the look and the file as they are. Photo only.
 *
 * Since Ed's MEM (his #225, Dec 17, built on this fork's) the places, BACK's settings and applying them are his
 * (com.rawr.camera.mem: MemSlot, MemStore, MemApplier), so Studio, Minimal and Original share the same five places.
 * This object keeps the fork's tray and key on top of them. Places saved before #225 move into his store once.
 */
internal object MemSlots {
    const val COUNT = MemStore.COUNT
    const val NAME_MAX = MemSlot.NAME_MAX
    private const val PREFS = "rawr_mem_slots"

    /** Ed's MEM for the capture screen in use (ClassicCaptureLayout sets it). */
    var session by mutableStateOf<MemSession?>(null)
    /** Whether Rawr's auto exposure is on (ClassicCaptureLayout), saved with a place as Ed's MEM does. */
    var rawrAe by mutableStateOf(false)

    val slots: List<MemSlot?> get() = session?.store?.slots ?: List(COUNT) { null }
    var open by mutableStateOf(false)
    /** The looks as the capture screen last had them (CaptureLayout), for the MEM key's value. */
    var profiles by mutableStateOf(RenderProfileQuickState())
    /** How the capture screen picks a look (CaptureLayout), for BACK from the MEM key. */
    var selectProfile: (RenderProfileSelection) -> Unit = {}
    /** The settings in use before the first place was applied, for BACK. */
    val before: MemSlot? get() = session?.store?.before?.value
    private var migrated = false

    /** Moves places saved before Ed's #225 (one key per place on this phone) into his store, once. */
    fun load(context: Context) {
        if (migrated) return
        val store = session?.store ?: return
        migrated = true
        val p = context.applicationContext.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
        val old = List(COUNT) { i -> p.getString("slot_$i", null)?.let(MemSlot::fromJson) }
        if (old.any { it != null } && store.slots.all { it == null }) {
            old.forEachIndexed { i, s -> if (s != null) store.save(i, s) }
            store.setOff() // saving marks a place as in use; after the move none is
        }
        if ((0 until COUNT).any { p.contains("slot_$it") })
            p.edit().apply { (0 until COUNT).forEach { remove("slot_$it") } }.apply()
    }

    fun lookLabel(key: String, profiles: RenderProfileQuickState): String =
        profiles.options.firstOrNull { it.id.key == key }?.label ?: if (key == profiles.selectedId.key) LookSheetState.label else key

    fun exposureLine(slot: MemSlot, state: CaptureUiState): String = slot.exposureLine(state.capabilities)
    /** Focus, look and file; the file in full (DNG+JPG, as the FILE key shows it), not Ed's short DNG+J (Paulo, Dec 17). */
    fun restLine(slot: MemSlot, profiles: RenderProfileQuickState): String = listOf(
        when (slot.focusMode) { FocusMode.Mf -> "MF"; FocusMode.AfLock -> "AF-L"; FocusMode.Af -> "AF" },
        lookLabel(slot.lookKey, profiles).uppercase(),
        if (slot.dng && slot.jpeg) "DNG+JPG" else if (slot.dng) "DNG" else "JPG"
    ).joinToString(" · ")

    fun back(state: CaptureUiState, profiles: RenderProfileQuickState): MemSlot? {
        val s = session ?: return null
        val slot = s.store.before.value ?: return null
        return if (s.applier.off(state, profiles, rawrAe)) slot else null
    }

    fun reset(state: CaptureUiState, dispatch: CaptureDispatch) {
        if (state.exposureControl.mode != ExposureMode.Auto) dispatch(SetExposureMode(ExposureMode.Auto))
        MemSlot.nearestId(state.capabilities.ev, "ev:0", false)?.let { dispatch(SetExposureCandidate(ExposureParameter.Ev, it)) }
        if (state.whiteBalanceMode != WhiteBalanceMode.Auto) dispatch(SetWhiteBalanceMode(WhiteBalanceMode.Auto))
        if (state.focus.mode != FocusMode.Af) dispatch(SetFocusMode(FocusMode.Af))
        session?.store?.let { it.clearBefore(); it.setOff() }
    }

    fun toggle() {
        open = !open
        if (open) { DockTray.close(); SliderBar.close(); DockLayout.claim("mem") }
    }

    fun save(i: Int, state: CaptureUiState, profiles: RenderProfileQuickState) {
        session?.store?.save(i, MemSlot.capture(state, profiles, rawrAe, ""))
    }

    fun rename(i: Int, name: String) { session?.store?.rename(i, name) }

    fun delete(i: Int) { session?.store?.delete(i) }

    /** The place in use now (shown on the MEM key), if any; as Ed's MEM shows it. */
    fun matching(state: CaptureUiState, profiles: RenderProfileQuickState): Int? {
        val store = session?.store ?: return null
        return MemApplier.inUse(store.slots, store.mode, state, profiles, rawrAe, store.settling).index
    }

    fun keyValue(state: CaptureUiState): String = keyValue(state, profiles)

    fun keyValue(state: CaptureUiState, profiles: RenderProfileQuickState): String =
        matching(state, profiles)?.let { i -> slots[i]?.name?.takeIf { it.isNotBlank() }?.uppercase() ?: "${i + 1}" } ?: "—"

    /** Applies place [i] through Ed's MEM; false outside Photo. */
    fun apply(i: Int, slot: MemSlot, state: CaptureUiState, profiles: RenderProfileQuickState): Boolean {
        val s = session ?: return false
        s.applier.apply(slot, state, profiles, rawrAe) ?: return false
        s.store.use(i, settling = true)
        return true
    }

    /** Applied again a moment later: a new exposure mode is taken by the camera on its next frame, and may seed values. */
    fun reapplyExposure(slot: MemSlot, state: CaptureUiState, dispatch: CaptureDispatch) {
        val caps = state.capabilities
        val m = state.exposureControl.mode
        if (m != slot.exposureMode) return
        if (m == ExposureMode.Manual || m == ExposureMode.ShutterPriority)
            MemSlot.nearestId(caps.shutter, slot.shutterId, true)?.let { dispatch(SetExposureCandidate(ExposureParameter.Shutter, it)) }
        if (m == ExposureMode.Manual || m == ExposureMode.IsoPriority)
            MemSlot.nearestId(caps.iso, slot.isoId, true)?.let { dispatch(SetExposureCandidate(ExposureParameter.Iso, it)) }
        if (m != ExposureMode.Manual)
            MemSlot.nearestId(caps.ev, slot.evId, false)?.let { dispatch(SetExposureCandidate(ExposureParameter.Ev, it)) }
    }
}

@Composable
internal fun MemTrayView(
    state: CaptureUiState,
    dispatch: CaptureDispatch,
    profiles: RenderProfileQuickState,
    onSelectProfile: (RenderProfileSelection) -> Unit,
    modifier: Modifier = Modifier
) {
    if (!MemSlots.open) return
    val context = LocalContext.current
    val haptics = LocalCaptureHaptics.current
    val help = LocalControlHelp.current
    val scope = rememberCoroutineScope()
    remember(MemSlots.session) { MemSlots.load(context) }
    var touched by remember { mutableIntStateOf(0) }
    var menuFor by remember { mutableStateOf<Int?>(null) }
    var renameFor by remember { mutableStateOf<Int?>(null) }
    val latest = androidx.compose.runtime.rememberUpdatedState(state)
    LaunchedEffect(touched, menuFor, renameFor) {
        if (menuFor != null || renameFor != null) return@LaunchedEffect
        delay(8_000)
        MemSlots.open = false
    }
    val focus = DockLayout.focus
    LaunchedEffect(focus) { if (focus != "mem" && focus.isNotEmpty()) MemSlots.open = false }
    LaunchedEffect(state.captureMode) { if (state.captureMode != com.rawr.camera.model.CaptureMode.Photo) MemSlots.open = false }
    val inUse = MemSlots.matching(state, profiles)

    fun summary(slot: MemSlot) = (if (slot.name.isNotBlank()) slot.name + ": " else "") +
        MemSlots.exposureLine(slot, latest.value) + " · " + MemSlots.restLine(slot, profiles)

    Column(
        modifier
            .fillMaxWidth()
            .padding(horizontal = 6.dp, vertical = 4.dp)
            .background(Color(0xFF0E0E10).copy(alpha = sheetAlpha(.94f, LocalKeysAlpha.current)), RoundedCornerShape(14.dp))
            .pointerInput(Unit) { detectTapGestures(onTap = {}) }
            .testTag("mem_tray")
            .padding(6.dp)
    ) {
        Row(Modifier.fillMaxWidth().padding(start = 6.dp, end = 6.dp, bottom = 4.dp), horizontalArrangement = Arrangement.SpaceBetween) {
            Text(tr("MEM"), color = overPicture(DockLayout.Label), fontFamily = CaptureMono, fontWeight = FontWeight.SemiBold,
                fontSize = 8.5.sp, letterSpacing = .8.sp, maxLines = 1)
            Text(tr("TAP APPLIES · HOLD SAVES"), color = overPicture(DockLayout.Label), fontFamily = CaptureMono, fontSize = 8.sp,
                letterSpacing = .5.sp, maxLines = 1)
        }
        Row(Modifier.fillMaxWidth().padding(bottom = 4.dp), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            MemSlots.before?.let { b ->
                MemAction("↩ BACK", MemSlots.exposureLine(b, state), "mem_back", Modifier.weight(1f)) {
                    haptics.selection()
                    MemSlots.back(latest.value, profiles)?.let { s ->
                        scope.launch { delay(500); MemSlots.reapplyExposure(s, latest.value, dispatch) }
                    }
                    help?.show("MEM: back to the settings before")
                    MemSlots.open = false
                }
            }
            MemAction("⟲ RESET", "AUTO · EV 0 · AWB · AF", "mem_reset", Modifier.weight(1f)) {
                haptics.selection()
                MemSlots.reset(latest.value, dispatch)
                help?.show("MEM: auto exposure, EV 0, auto white balance, AF")
                MemSlots.open = false
            }
        }
        MemSlots.slots.forEachIndexed { i, slot ->
            val current = inUse == i
            Box(Modifier.fillMaxWidth().height(1.dp).background(Color.White.copy(alpha = .06f)))
            Row(
                Modifier.fillMaxWidth().height(44.dp)
                    .testTag("mem_slot_$i")
                    .captureCombinedClickable(
                        shape = RoundedCornerShape(8.dp),
                        onLongClickLabel = "Save or edit MEM ${i + 1}",
                        onLongClick = {
                            haptics.longPress()
                            touched++
                            if (slot == null) {
                                MemSlots.save(i, latest.value, profiles)
                                help?.show("MEM ${i + 1} saved: " + summary(MemSlot.capture(latest.value, profiles, MemSlots.rawrAe, "")))
                            } else menuFor = i
                        }
                    ) {
                        touched++
                        if (slot == null) {
                            help?.show("MEM ${i + 1} is empty: hold to save the settings in use.")
                            return@captureCombinedClickable
                        }
                        haptics.selection()
                        if (!MemSlots.apply(i, slot, latest.value, profiles)) return@captureCombinedClickable
                        scope.launch { delay(500); MemSlots.reapplyExposure(slot, latest.value, dispatch) }
                        help?.show("MEM ${i + 1}: " + summary(slot))
                        MemSlots.open = false
                    }
                    .padding(horizontal = 8.dp),
                verticalAlignment = Alignment.CenterVertically
            ) {
                val numberColor = if (current) DockLayout.AccentText else overPicture(DockLayout.Idle)
                Text(tr((i + 1).toString() + (slot?.name?.takeIf { it.isNotBlank() }?.let { " $it" } ?: "")),
                    color = numberColor, fontFamily = CaptureMono, fontWeight = FontWeight.SemiBold, fontSize = 13.sp,
                    maxLines = 1, softWrap = false, modifier = Modifier.width(if (slot?.name.isNullOrBlank()) 22.dp else 92.dp))
                Spacer(Modifier.width(8.dp))
                Column(Modifier.weight(1f)) {
                    if (slot == null) {
                        Text(tr("EMPTY"), color = Color(0xFF666666), fontFamily = CaptureMono, fontWeight = FontWeight.SemiBold,
                            fontSize = 11.sp, maxLines = 1)
                        Text(tr("HOLD TO SAVE"), color = overPicture(DockLayout.Label), fontFamily = CaptureMono, fontSize = 9.sp, maxLines = 1)
                    } else {
                        Text(tr(MemSlots.exposureLine(slot, state)), color = if (current) DockLayout.AccentText else overPicture(DockLayout.Idle),
                            fontFamily = CaptureMono, fontWeight = FontWeight.SemiBold, fontSize = 11.sp, maxLines = 1,
                            modifier = Modifier.marqueeIfLong())
                        Text(tr(MemSlots.restLine(slot, profiles)), color = overPicture(DockLayout.Label), fontFamily = CaptureMono, fontSize = 9.sp, maxLines = 1,
                            modifier = Modifier.marqueeIfLong())
                    }
                }
            }
        }
    }

    menuFor?.let { i ->
        AlertDialog(
            onDismissRequest = { menuFor = null },
            title = { Text(tr("MEM ${i + 1}" + (MemSlots.slots[i]?.name?.takeIf { it.isNotBlank() }?.let { " $it" } ?: ""))) },
            text = {
                Column {
                    TextButton(onClick = {
                        MemSlots.save(i, latest.value, profiles)
                        help?.show("MEM ${i + 1} saved: " + summary(MemSlot.capture(latest.value, profiles, MemSlots.rawrAe, "")))
                        menuFor = null
                    }) { Text(tr("Save here")) }
                    TextButton(onClick = { renameFor = i; menuFor = null }) { Text(tr("Rename")) }
                    TextButton(onClick = { MemSlots.delete(i); menuFor = null }) {
                        Text(tr("Delete"), color = Color(0xFFFF7A5C))
                    }
                }
            },
            confirmButton = {},
            dismissButton = { TextButton(onClick = { menuFor = null }) { Text(tr("Cancel")) } }
        )
    }

    renameFor?.let { i ->
        var text by remember(i) { mutableStateOf(MemSlots.slots[i]?.name.orEmpty()) }
        AlertDialog(
            onDismissRequest = { renameFor = null },
            title = { Text(tr("Name MEM ${i + 1}")) },
            text = {
                OutlinedTextField(
                    value = text,
                    onValueChange = { text = MemSlot.cleanName(it) },
                    singleLine = true,
                    placeholder = { Text(tr("Up to ${MemSlots.NAME_MAX} letters")) },
                    keyboardOptions = KeyboardOptions(capitalization = KeyboardCapitalization.Characters),
                    modifier = Modifier.testTag("mem_rename_field")
                )
            },
            confirmButton = { TextButton(onClick = { MemSlots.rename(i, text); renameFor = null }) { Text(tr("Save")) } },
            dismissButton = { TextButton(onClick = { renameFor = null }) { Text(tr("Cancel")) } }
        )
    }
}

@Composable
private fun MemAction(title: String, detail: String, tag: String, modifier: Modifier, onClick: () -> Unit) {
    Column(
        modifier
            .background(Color(0xFF1D1D20).copy(alpha = LocalKeysAlpha.current), RoundedCornerShape(8.dp))
            .testTag(tag)
            .captureCombinedClickable(shape = RoundedCornerShape(8.dp), onClick = onClick)
            .padding(horizontal = 8.dp, vertical = 6.dp)
    ) {
        Text(tr(title), color = overPicture(DockLayout.Idle), fontFamily = CaptureMono, fontWeight = FontWeight.SemiBold, fontSize = 11.sp,
            maxLines = 1)
        Text(tr(detail), color = overPicture(DockLayout.Label), fontFamily = CaptureMono, fontSize = 9.sp, maxLines = 1,
            modifier = Modifier.marqueeIfLong())
    }
}
