package com.rawr.camera.mem

import com.rawr.camera.architecture.CaptureDispatch
import com.rawr.camera.i18n.tr
import com.rawr.camera.architecture.SetOutputFormat
import com.rawr.camera.architecture.LockWhiteBalance
import com.rawr.camera.architecture.SetExposureCandidate
import com.rawr.camera.architecture.SetExposureMode
import com.rawr.camera.architecture.SetFocusMode
import com.rawr.camera.architecture.SetManualFocus
import com.rawr.camera.architecture.SetWhiteBalanceMode
import com.rawr.camera.model.CaptureMode
import com.rawr.camera.model.CaptureOutputFormat
import com.rawr.camera.model.CaptureUiState
import com.rawr.camera.model.ExposureMode
import com.rawr.camera.model.ExposureParameter
import com.rawr.camera.model.FocusMode
import com.rawr.camera.model.RenderProfileQuickState
import com.rawr.camera.model.RenderProfileSelection
import com.rawr.camera.model.WhiteBalanceMode

/** What applying a place did: [notes] name what this lens could not take as saved. */
class MemResult(val notes: List<String>)

/**
 * Puts a [MemSlot] on the capture screen, and takes it back. The look is chosen through [selectLook] because the
 * capture screen picks it outside the dispatcher.
 */
class MemApplier(
    private val store: MemStore,
    private val dispatch: CaptureDispatch,
    private val selectLook: (RenderProfileSelection) -> Unit,
    private val setRawrAe: (Boolean) -> Unit
) {
    /**
     * Applies [slot]; false (and nothing changes) outside Photo. The settings in use are kept first so [off] can
     * return to them; moving from one slot to another keeps what is already kept.
     */
    fun apply(slot: MemSlot, state: CaptureUiState, looks: RenderProfileQuickState, rawrAe: Boolean): MemResult? {
        if (state.captureMode != CaptureMode.Photo) return null
        // Settings to go back to: the ones in use before MEM was used. They are kept whenever the user leaves their own
        // settings for a slot, even if those happen to equal a slot's; moving between slots keeps what is already kept.
        val keep = when (store.mode) {
            is MemMode.Slot -> store.before.value == null
            MemMode.Off -> true
            // After a restart: the settings of a slot still count as MEM; anything else is the user's own.
            MemMode.Unknown -> matching(store.slots, state, looks, rawrAe) == null || store.before.value == null
        }
        if (keep) store.rememberBefore(MemSlot.capture(state, looks, rawrAe, ""))
        put(slot, state, looks, rawrAe)
        return MemResult(notes(slot, state, looks))
    }

    /** What this lens could not take as saved: a mode it lacks, a value it has not, a look that is gone. */
    private fun notes(slot: MemSlot, state: CaptureUiState, looks: RenderProfileQuickState): List<String> {
        val caps = state.capabilities
        val out = mutableListOf<String>()
        val supported = slot.exposureMode in caps.supportedExposureModes
        if (!supported) out += "${tr(modeName(slot.exposureMode))} ${tr("not on this lens")}"
        val m = if (supported) slot.exposureMode else state.exposureControl.mode
        fun near(label: String, cap: com.rawr.camera.model.DiscreteExposureCapability, id: String, log: Boolean) {
            val n = MemSlot.nearestId(cap, id, log)
            if (n != null && n != id) out += "${tr(label)} ≈ ${cap.candidate(n)?.displayLabel}"
        }
        if (m == ExposureMode.Manual || m == ExposureMode.ShutterPriority) near("Shutter", caps.shutter, slot.shutterId, true)
        if (m == ExposureMode.Manual || m == ExposureMode.IsoPriority) near("ISO", caps.iso, slot.isoId, true)
        if (m != ExposureMode.Manual) near("EV", caps.ev, slot.evId, false)
        if (slot.lookKey != looks.selectedId.key && looks.options.none { it.id.key == slot.lookKey }) out += tr("Look not found")
        return out
    }

    private fun modeName(mode: ExposureMode) = when (mode) {
        ExposureMode.Auto -> "Auto"
        ExposureMode.Manual -> "Manual"
        ExposureMode.ShutterPriority -> "Shutter"
        ExposureMode.IsoPriority -> "ISO"
    }

    /** Puts back the settings kept before a slot was applied (MEM off); false when there is nothing to return to. */
    fun off(state: CaptureUiState, looks: RenderProfileQuickState, rawrAe: Boolean): Boolean {
        if (state.captureMode != CaptureMode.Photo) return false
        val slot = store.before.value ?: return false
        put(slot, state, looks, rawrAe)
        store.clearBefore()
        store.setOff()
        return true
    }

    private fun put(slot: MemSlot, state: CaptureUiState, looks: RenderProfileQuickState, rawrAe: Boolean) {
        // A lens without the place's exposure mode keeps the one it has, and takes only the values that mode uses.
        val mode = slot.exposureMode.takeIf { it in state.capabilities.supportedExposureModes } ?: state.exposureControl.mode
        // The AE engine only matters when the camera meters: Manual neither shows it nor switches it.
        if (mode != ExposureMode.Manual) slot.rawrAe?.takeIf { it != rawrAe }?.let(setRawrAe)
        if (state.exposureControl.mode != mode) dispatch(SetExposureMode(mode))
        putExposure(slot, state, mode)
        if (slot.wbMode == WhiteBalanceMode.ManualTempTint) dispatch(LockWhiteBalance(slot.wbTempK, slot.wbTint))
        else if (state.whiteBalanceMode != slot.wbMode) dispatch(SetWhiteBalanceMode(slot.wbMode))
        if (state.focus.mode != slot.focusMode) dispatch(SetFocusMode(slot.focusMode))
        if (slot.focusMode == FocusMode.Mf) dispatch(SetManualFocus(slot.mfNormalized))
        if (slot.lookKey != looks.selectedId.key) {
            looks.options.firstOrNull { it.id.key == slot.lookKey }?.let { selectLook(it.id) }
        }
        putFormat(slot, state)
    }

    private fun putExposure(slot: MemSlot, state: CaptureUiState, m: ExposureMode) {
        val caps = state.capabilities
        if (m == ExposureMode.Manual || m == ExposureMode.ShutterPriority)
            MemSlot.nearestId(caps.shutter, slot.shutterId, true)?.let { dispatch(SetExposureCandidate(ExposureParameter.Shutter, it)) }
        if (m == ExposureMode.Manual || m == ExposureMode.IsoPriority)
            MemSlot.nearestId(caps.iso, slot.isoId, true)?.let { dispatch(SetExposureCandidate(ExposureParameter.Iso, it)) }
        if (m != ExposureMode.Manual)
            MemSlot.nearestId(caps.ev, slot.evId, false)?.let { dispatch(SetExposureCandidate(ExposureParameter.Ev, it)) }
    }

    private fun putFormat(slot: MemSlot, state: CaptureUiState) {
        if (state.capabilities.dngOnly) return
        val want = CaptureOutputFormat.from(slot.dng, slot.jpeg)
        if (CaptureOutputFormat.from(state.dngEnabled, state.jpegEnabled) != want) dispatch(SetOutputFormat(want))
    }

    companion object {
        /**
         * [slot] as this lens takes it: a mode the lens lacks stays the mode in use, values the lens has not become the
         * nearest it has, and white balance, focus, look and file the lens cannot take stay as they are now. What
         * applying leaves on screen, so a place applied with substitutions still counts as in use.
         */
        internal fun resolve(slot: MemSlot, state: CaptureUiState, looks: RenderProfileQuickState): MemSlot {
            val caps = state.capabilities
            val now = state.exposureControl
            val format = CaptureOutputFormat.from(state.dngEnabled, state.jpegEnabled)
            return slot.copy(
                exposureMode = slot.exposureMode.takeIf { it in caps.supportedExposureModes } ?: now.mode,
                shutterId = MemSlot.nearestId(caps.shutter, slot.shutterId, true) ?: slot.shutterId,
                isoId = MemSlot.nearestId(caps.iso, slot.isoId, true) ?: slot.isoId,
                evId = MemSlot.nearestId(caps.ev, slot.evId, false) ?: slot.evId,
                wbMode = if (slot.wbMode == WhiteBalanceMode.ManualTempTint && !caps.manualWhiteBalanceSupported)
                    state.whiteBalanceMode else slot.wbMode,
                focusMode = when {
                    slot.focusMode == FocusMode.Mf && !caps.manualFocus.supported -> state.focus.mode
                    slot.focusMode == FocusMode.AfLock && !caps.tapAfSupported -> state.focus.mode
                    else -> slot.focusMode
                },
                lookKey = slot.lookKey.takeIf { k -> looks.options.any { it.id.key == k } } ?: looks.selectedId.key,
                dng = if (caps.dngOnly) format.dng else slot.dng,
                jpeg = if (caps.dngOnly) format.jpeg else slot.jpeg
            )
        }

        /** Where MEM stands: the slot ([index], null for none), whether the settings moved off it, and whether OFF is chosen. */
        class InUse(val index: Int?, val modified: Boolean, val off: Boolean)

        fun inUse(
            slots: List<MemSlot?>, mode: MemMode, state: CaptureUiState, looks: RenderProfileQuickState, rawrAe: Boolean,
            settling: Boolean = false
        ): InUse {
            if (mode == MemMode.Off) return InUse(null, false, true)
            val chosen = (mode as? MemMode.Slot)?.index?.takeIf { slots.getOrNull(it) != null }
            if (chosen != null) return InUse(chosen, !settling && !matches(slots[chosen]!!, state, looks, rawrAe), false)
            return InUse(matching(slots, state, looks, rawrAe), false, false)
        }

        /** The first slot whose settings are the ones in use now, if any. */
        fun matching(slots: List<MemSlot?>, state: CaptureUiState, looks: RenderProfileQuickState, rawrAe: Boolean): Int? =
            slots.indexOfFirst { it != null && matches(it, state, looks, rawrAe) }.takeIf { it >= 0 }

        /** Whether the settings in use are [saved]'s: compared by id, as this lens would take them. */
        fun matches(saved: MemSlot, state: CaptureUiState, looks: RenderProfileQuickState, rawrAe: Boolean): Boolean {
            val now = MemSlot.capture(state, looks, rawrAe, "")
            val s = resolve(saved, state, looks)
            return s.exposureMode == now.exposureMode && (s.exposureMode == ExposureMode.Manual || s.rawrAe == null || s.rawrAe == rawrAe) &&
                (s.exposureMode == ExposureMode.Auto || s.exposureMode == ExposureMode.IsoPriority || s.shutterId == now.shutterId) &&
                (s.exposureMode == ExposureMode.Auto || s.exposureMode == ExposureMode.ShutterPriority || s.isoId == now.isoId) &&
                (s.exposureMode == ExposureMode.Manual || s.evId == now.evId) &&
                s.wbMode == now.wbMode &&
                (s.wbMode != WhiteBalanceMode.ManualTempTint || (s.wbTempK == now.wbTempK && s.wbTint == now.wbTint)) &&
                s.focusMode == now.focusMode && s.lookKey == now.lookKey && s.dng == now.dng && s.jpeg == now.jpeg
        }
    }
}
