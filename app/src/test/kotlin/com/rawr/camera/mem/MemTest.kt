package com.rawr.camera.mem

import com.rawr.camera.architecture.CaptureAction
import com.rawr.camera.architecture.SetOutputFormat
import com.rawr.camera.architecture.LockWhiteBalance
import com.rawr.camera.architecture.SetExposureCandidate
import com.rawr.camera.architecture.SetExposureMode
import com.rawr.camera.architecture.SetFocusMode
import com.rawr.camera.architecture.SetManualFocus
import com.rawr.camera.architecture.SetWhiteBalanceMode
import com.rawr.camera.fixtures.CaptureFixtures
import com.rawr.camera.model.CaptureUiState
import com.rawr.camera.model.DiscreteExposureCapability
import com.rawr.camera.model.ExposureCandidate
import com.rawr.camera.model.ExposureControlState
import com.rawr.camera.model.CaptureOutputFormat
import com.rawr.camera.model.ExposureMode
import com.rawr.camera.model.ExposureParameter
import com.rawr.camera.model.FocusMode
import com.rawr.camera.model.RenderProfileQuickOption
import com.rawr.camera.model.RenderProfileQuickState
import com.rawr.camera.model.RenderProfileSelection
import com.rawr.camera.model.WhiteBalanceMode
import com.rawr.camera.settings.model.AgxPreset
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertNotNull
import kotlin.test.assertNull
import kotlin.test.assertTrue

class MemTest {
    /** The settings' copy of the places: what a real change would store and a restart would read back. */
    private class Saved { var slots: List<MemSlot?> = emptyList() }

    private fun store(memory: MemStorage = Memory(), saved: Saved = Saved()) =
        MemStore({ saved.slots }, { saved.slots = it }, memory)

    private class Memory : MemStorage {
        val map = mutableMapOf<String, String>()
        override fun read(key: String) = map[key]
        override fun write(key: String, value: String?) { if (value == null) map.remove(key) else map[key] = value }
    }

    private fun cap(prefix: String, values: List<Long>, label: (Long) -> String = { it.toString() }) =
        values.map { ExposureCandidate("$prefix:$it", label(it)) }.let {
            DiscreteExposureCapability(it, emptySet(), it.first().id)
        }

    private val shutter = cap("ss", listOf(1_000_000L, 4_000_000L, 16_000_000L, 66_000_000L))
    private val iso = cap("iso", listOf(50L, 100L, 200L, 400L, 800L, 1600L))
    private val ev = cap("ev", listOf(-6L, -3L, 0L, 3L, 6L))
    private val agx = RenderProfileSelection.Agx(AgxPreset.entries.first())
    private val aeSet = mutableListOf<Boolean>()
    private val looks = RenderProfileQuickState(
        options = listOf(
            RenderProfileQuickOption(RenderProfileSelection.BuiltIn(com.rawr.camera.settings.model.ColorRenderProfile.RawrBase), "NTRL"),
            RenderProfileQuickOption(agx, "AGX")
        )
    )

    private fun state(
        mode: ExposureMode = ExposureMode.Auto,
        shutterId: String = "ss:4000000", isoId: String = "iso:100", evId: String = "ev:0",
        wb: WhiteBalanceMode = WhiteBalanceMode.Auto, dng: Boolean = true, jpeg: Boolean = true,
        focus: FocusMode = FocusMode.Af, dngOnly: Boolean = false
    ): CaptureUiState {
        val caps = CaptureFixtures.baseline().copy(shutter = shutter, iso = iso, ev = ev, dngOnly = dngOnly)
        return CaptureUiState(caps).copy(
            exposureControl = ExposureControlState(mode, shutterId, isoId, evId),
            whiteBalanceMode = wb, dngEnabled = dng, jpegEnabled = jpeg,
            focus = CaptureUiState(caps).focus.copy(mode = focus)
        )
    }

    private fun slot(name: String = "", mode: ExposureMode = ExposureMode.Manual) = MemSlot.capture(
        state(mode, "ss:16000000", "iso:800", "ev:3", WhiteBalanceMode.ManualTempTint, false, true, FocusMode.Mf)
            .copy(whiteBalanceTemperatureK = 4300, whiteBalanceTint = -5),
        looks.copy(selectedId = agx), true, name
    )

    @Test fun slotSurvivesJson() {
        val s = slot("night")
        assertEquals(s, MemSlot.fromJson(s.toJson()))
        assertNull(MemSlot.fromJson("not json"))
    }

    @Test fun aTypedNameBecomesCapitalsOfAtMostEightLetters() {
        assertEquals("NIGHT OW", MemSlot.cleanName("night owl long"))
        assertEquals("", MemSlot.cleanName(""))
    }

    @Test fun nameIsTrimmedToEightLetters() {
        assertEquals("abcdefgh", slot("  abcdefghij ").name)
    }

    @Test fun nearestIdKeepsAnIdTheLensHasAndOtherwiseTheClosest() {
        assertEquals("iso:200", MemSlot.nearestId(iso, "iso:200", true))
        assertEquals("iso:1600", MemSlot.nearestId(iso, "iso:3200", true))
        assertEquals("iso:100", MemSlot.nearestId(iso, "iso:120", true))
        assertEquals("ev:3", MemSlot.nearestId(ev, "ev:2", false))
        assertEquals("ss:16000000", MemSlot.nearestId(shutter, "ss:12000000", true))
        assertNull(MemSlot.nearestId(iso, "wb:5", true))
    }

    @Test fun storeKeepsPlacesAcrossInstances() {
        val memory = Memory()
        val saved = Saved()
        val a = store(memory, saved)
        a.save(1, slot("one")); a.save(3, slot("three"))
        a.rename(3, " renamed-too-long ")
        a.delete(1)
        a.save(9, slot("out of range"))
        val b = store(memory, saved)
        assertNull(b.slots[1])
        assertEquals("renamed-", b.slots[3]?.name)
        assertEquals(MemStore.COUNT, b.slots.size)
    }

    @Test fun savingOverAPlaceKeepsItsNameUnlessGivenANewOne() {
        val store = store()
        store.save(2, slot("night"))
        store.save(2, slot("").copy(isoId = "iso:50"))
        assertEquals("night", store.slots[2]?.name)
        assertEquals("iso:50", store.slots[2]?.isoId)
        store.save(2, slot("dusk"))
        assertEquals("dusk", store.slots[2]?.name)
        store.save(4, slot(""))
        assertEquals("", store.slots[4]?.name)
    }

    @Test fun twoChangesInARowSurviveBeforeTheSettingsCatchUp() {
        val saved = Saved()
        val stale = object : MemStorage by Memory() {}
        val store = MemStore({ saved.slots }, { /* the settings have not caught up */ }, stale)
        store.save(0, slot("one"))
        store.rename(0, "two")
        store.save(1, slot("other"))
        assertEquals("two", store.slots[0]?.name)
        assertEquals("other", store.slots[1]?.name)
    }

    @Test fun placesRoundTripThroughTheSettingsText() {
        val places = listOf(slot("a"), null, slot("c").copy(rawrAe = false), null, null)
        assertEquals(places, MemSlot.decodeAll(MemSlot.encodeAll(places)))
        assertNull(MemSlot.encodeAll(List(5) { null }))
        assertEquals(emptyList(), MemSlot.decodeAll(null))
        assertEquals(emptyList(), MemSlot.decodeAll("not json"))
        assertEquals(listOf<MemSlot?>(null, null), MemSlot.decodeAll("""["","{bad"]"""))
    }

    @Test fun applyingSaysWhatTheLensCouldNotTake() {
        val noManual = state(ExposureMode.Auto).let {
            it.copy(capabilities = it.capabilities.copy(supportedExposureModes = setOf(ExposureMode.Auto)))
        }
        val applier = MemApplier(store(), {}, {}, {})
        val r = applier.apply(slot("m", ExposureMode.Manual).copy(isoId = "iso:3200", lookKey = "gone"), noManual, looks, true)
        assertEquals(listOf("Manual not on this lens", "Look not found"), r?.notes)
        val full = applier.apply(slot("m").copy(isoId = "iso:3200"), state(), looks, true)
        assertEquals(listOf("ISO ≈ 1600"), full?.notes)
    }

    @Test fun beforeSurvivesRestartsUntilCleared() {
        val memory = Memory()
        val store = store(memory)
        store.rememberBefore(slot("first"))
        store.rememberBefore(slot("second"))
        assertEquals("second", store(memory).before.value?.name)
        store.clearBefore()
        assertNull(store(memory).before.value)
    }

    @Test fun applyDispatchesWhatDiffersAndNearestValues() {
        val sent = mutableListOf<CaptureAction>()
        val picked = mutableListOf<RenderProfileSelection>()
        val applier = MemApplier(store(), { sent += it }, { picked += it }, { aeSet += it })
        val s = slot().copy(isoId = "iso:3200")
        applier.apply(s, state(), looks, true)
        assertEquals(
            listOf<CaptureAction>(
                SetExposureMode(ExposureMode.Manual),
                SetExposureCandidate(ExposureParameter.Shutter, "ss:16000000"),
                SetExposureCandidate(ExposureParameter.Iso, "iso:1600"),
                LockWhiteBalance(4300, -5),
                SetFocusMode(FocusMode.Mf),
                SetManualFocus(s.mfNormalized),
                SetOutputFormat(CaptureOutputFormat.Jpeg)
            ),
            sent
        )
        assertEquals(listOf<RenderProfileSelection>(agx), picked)
    }

    @Test fun theAeEngineIsSwitchedOnlyWhenItDiffers() {
        aeSet.clear()
        val applier = MemApplier(store(), {}, {}, { aeSet += it })
        val auto = slot(mode = ExposureMode.Auto)
        applier.apply(auto.copy(rawrAe = false), state(), looks, true)
        applier.apply(auto.copy(rawrAe = true), state(), looks, true)
        applier.apply(auto.copy(rawrAe = null), state(), looks, false)
        assertEquals(listOf(false), aeSet)
        // Manual does not meter, so it leaves the engine alone.
        applier.apply(slot().copy(rawrAe = true), state(), looks, false)
        assertEquals(listOf(false), aeSet)
    }

    @Test fun offIsAlwaysAvailableAfterApplyingEvenWhenTheSettingsWereASlotsAlready() {
        val store = store()
        val applier = MemApplier(store, {}, {}, {})
        val one = slot("one"); val two = slot("two").copy(isoId = "iso:3200")
        store.save(0, one); store.save(1, two) // saving leaves slot 2 chosen, the settings equal to it
        applier.apply(one, stateOf(two), looks, true)
        assertEquals(MemSlot.capture(stateOf(two), looks, true, ""), store.before.value)
        // Nothing chosen yet (after a restart) with the settings equal to a slot: still kept.
        val fresh = store()
        fresh.save(0, one); fresh.setOff(); fresh.clearBefore()
        MemApplier(fresh, {}, {}, {}).apply(two, stateOf(one), looks, true)
        assertNotNull(fresh.before.value)
    }

    @Test fun quickChangesBeforeTheSettingsCatchUpAreAllKept() {
        var shown: List<MemSlot?> = emptyList() // what the settings show: it lags behind what is committed
        val written = mutableListOf<List<MemSlot?>>()
        val store = MemStore({ shown }, { written += it }, Memory())
        store.save(0, slot("a"))
        store.save(1, slot("b")) // before the settings showed the first change
        store.rename(0, "z")
        assertEquals(listOf("z", "b"), store.slots.take(2).map { it?.name })
        shown = written[0] // the settings catch up one change at a time
        assertEquals(listOf("z", "b"), store.slots.take(2).map { it?.name })
        shown = written[1]
        assertEquals(listOf("z", "b"), store.slots.take(2).map { it?.name })
        shown = written[2]
        assertEquals(listOf("z", "b"), store.slots.take(2).map { it?.name })
        // Changed from outside since (a restored backup): the old changes are not put back over it.
        shown = listOf(slot("mine"), null, null, null, null)
        assertEquals("mine", store.slots[0]?.name)
    }

    @Test fun aChosenSlotStaysInUseWhenSettingsChangeUntilOffOrAnotherSlot() {
        val store = store()
        val now = state(ExposureMode.Manual, "ss:16000000", "iso:800", "ev:3", WhiteBalanceMode.ManualTempTint, false, true, FocusMode.Mf)
            .copy(whiteBalanceTemperatureK = 4300, whiteBalanceTint = -5)
        val inAgx = looks.copy(selectedId = agx)
        store.save(0, slot("a")); store.save(1, slot("b")) // identical settings
        // Not told yet: the first matching slot shows, unmodified.
        store.setOff(); store.use(1)
        var u = MemApplier.inUse(store.slots, store.mode, now, inAgx, true)
        assertEquals(1, u.index); assertFalse(u.modified) // the chosen one, not the first match
        // A setting changes: the slot is still the one in use, marked modified; OFF is not chosen.
        val moved = now.copy(whiteBalanceTemperatureK = 5000)
        u = MemApplier.inUse(store.slots, store.mode, moved, inAgx, true)
        assertEquals(1, u.index); assertTrue(u.modified); assertFalse(u.off)
        // OFF: no slot, even though the settings equal one.
        store.setOff()
        u = MemApplier.inUse(store.slots, store.mode, now, inAgx, true)
        assertNull(u.index); assertTrue(u.off)
        // Deleting the chosen slot leaves it to the settings.
        store.use(1); store.delete(1)
        u = MemApplier.inUse(store.slots, store.mode, now, inAgx, true)
        assertEquals(0, u.index); assertFalse(u.modified)
    }

    @Test fun aSlotJustTappedIsNotModifiedWhileTheCameraCatchesUp() {
        val store = store()
        val now = state(ExposureMode.Manual, "ss:16000000", "iso:800", "ev:3", WhiteBalanceMode.ManualTempTint, false, true, FocusMode.Mf)
            .copy(whiteBalanceTemperatureK = 4300, whiteBalanceTint = -5)
        val inAgx = looks.copy(selectedId = agx)
        store.save(0, slot("a"))
        val other = now.copy(whiteBalanceTemperatureK = 5000) // the camera before it shows the slot
        store.use(0, settling = true)
        assertFalse(MemApplier.inUse(store.slots, store.mode, other, inAgx, true, store.settling).modified)
        store.settled()
        assertTrue(MemApplier.inUse(store.slots, store.mode, other, inAgx, true, store.settling).modified)
    }

    @Test fun movingBetweenSlotsKeepsTheSettingsBeforeMemAndOffReturnsToThem() {
        val store = store()
        val applier = MemApplier(store, {}, {}, {})
        val one = slot("one"); val two = slot("two").copy(isoId = "iso:3200")
        store.save(0, one); store.save(1, two)
        store.setOff()
        val normal = state(ExposureMode.Auto)
        applier.apply(one, normal, looks, true); store.use(0)
        val modified = stateOf(one).copy(whiteBalanceTemperatureK = 5000)
        applier.apply(two, modified, looks, true); store.use(1) // from a modified slot: the first normal stays
        assertEquals(MemSlot.capture(normal, looks, true, ""), store.before.value)
        applier.off(stateOf(two), looks, true)
        assertEquals(MemMode.Off, store.mode)
        assertNull(store.before.value)
    }

    @Test fun theFullViewListsEverySettingTheModeUses() {
        val caps = state().capabilities
        val manual = slot("night").details(caps, "AgX").toMap()
        assertEquals("Manual", manual["Exposure mode"])
        assertEquals("ISO 800".removePrefix("ISO "), manual["ISO"])
        assertNull(manual["EV"]) // Manual has no EV
        assertNull(manual["AE engine"]) // nor an engine
        assertTrue(manual["White balance"]!!.startsWith("4300K"))
        assertTrue(manual["Focus"]!!.startsWith("Manual focus"))
        assertEquals("AgX", manual["Look"])
        val auto = slot("a", ExposureMode.Auto).details(caps, "AgX").toMap()
        assertNull(auto["Shutter"]); assertNull(auto["ISO"])
        assertEquals("Rawr AE", auto["AE engine"])
        assertNotNull(auto["EV"])
    }

    @Test fun aSlotSavedBeforeTheEngineWasKeptStillLoadsAndMatchesEither() {
        val old = slot().copy(rawrAe = null)
        assertNull(MemSlot.fromJson(old.toJson())?.rawrAe)
        val now = state(ExposureMode.Manual, "ss:16000000", "iso:800", "ev:3", WhiteBalanceMode.ManualTempTint, false, true, FocusMode.Mf)
            .copy(whiteBalanceTemperatureK = 4300, whiteBalanceTint = -5)
        val inAgx = looks.copy(selectedId = agx)
        assertEquals(0, MemApplier.matching(listOf(old), now, inAgx, true))
        assertEquals(0, MemApplier.matching(listOf(old), now, inAgx, false))
        assertEquals(0, MemApplier.matching(listOf(old.copy(rawrAe = false)), now, inAgx, true)) // Manual: engine ignored
        val auto = slot("a", ExposureMode.Auto).copy(rawrAe = false)
        assertNull(MemApplier.matching(listOf(auto), stateOf(auto), inAgx, true))
        assertEquals(0, MemApplier.matching(listOf(auto), stateOf(auto), inAgx, false))
    }

    @Test fun applyLeavesAlreadyMatchingSettingsAlone() {
        val sent = mutableListOf<CaptureAction>()
        val applier = MemApplier(store(), { sent += it }, {}, {})
        val auto = MemSlot.capture(state(), looks, true, "")
        applier.apply(auto, state(), looks, true)
        assertEquals(listOf<CaptureAction>(SetExposureCandidate(ExposureParameter.Ev, "ev:0")), sent)
    }

    @Test fun dngOnlyLensKeepsItsFormat() {
        val sent = mutableListOf<CaptureAction>()
        MemApplier(store(), { sent += it }, {}, {}).apply(slot(), state(dngOnly = true), looks, true)
        assertFalse(sent.any { it is SetOutputFormat })
    }

    @Test fun backReturnsToTheSettingsBeforeThePlace() {
        val sent = mutableListOf<CaptureAction>()
        val store = store()
        val applier = MemApplier(store, { sent += it }, {}, {})
        val a = slot("a")
        val start = state(ExposureMode.Auto, evId = "ev:-3")
        store.save(0, a)
        assertNotNull(applier.apply(a, start, looks, true))
        sent.clear()
        assertTrue(applier.off(stateOf(a), looks, true))
        assertEquals(
            listOf<CaptureAction>(
                SetExposureMode(ExposureMode.Auto),
                SetExposureCandidate(ExposureParameter.Ev, "ev:-3"),
                SetWhiteBalanceMode(WhiteBalanceMode.Auto),
                SetFocusMode(FocusMode.Af),
                SetOutputFormat(CaptureOutputFormat.DngAndJpeg)
            ),
            sent
        )
        assertNull(store.before.value)
        assertFalse(applier.off(start, looks, true))
    }

    @Test fun movingBetweenPlacesKeepsTheSettingsBeforeMemEvenAfterAHandChange() {
        val store = store()
        val applier = MemApplier(store, {}, {}, {})
        val a = slot("a"); val b = slot("b").copy(isoId = "iso:50")
        store.save(0, a); store.save(1, b)
        val mine = state(ExposureMode.Auto, evId = "ev:-3")
        applier.apply(a, mine, looks, true)
        val firstBefore = store.before.value
        // In place a now: applying b keeps what BACK has.
        val lookA = looks.copy(selectedId = agx)
        applier.apply(b, stateOf(a), lookA, true)
        assertEquals(firstBefore, store.before.value)
        // The photographer changes something by hand inside a chosen slot, then applies b: OFF still goes back to the
        // settings from before MEM was used, not to the hand-modified ones.
        val changed = stateOf(a).copy(exposureControl = stateOf(a).exposureControl.copy(requestedIsoId = "iso:400"))
        applier.apply(b, changed, lookA, true)
        assertEquals(firstBefore, store.before.value)
    }

    @Test fun aLensWithoutTheModeKeepsItsModeAndOnlyItsValues() {
        val sent = mutableListOf<CaptureAction>()
        val noManual = state(ExposureMode.Auto).let {
            it.copy(capabilities = it.capabilities.copy(supportedExposureModes = setOf(ExposureMode.Auto)))
        }
        MemApplier(store(), { sent += it }, {}, {}).apply(slot("m", ExposureMode.Manual), noManual, looks, true)
        assertFalse(sent.any { it is SetExposureMode })
        assertEquals(
            listOf<CaptureAction>(SetExposureCandidate(ExposureParameter.Ev, "ev:3")),
            sent.filterIsInstance<SetExposureCandidate>()
        )
    }

    @Test fun nothingIsAppliedOutsidePhoto() {
        val sent = mutableListOf<CaptureAction>()
        val video = state().copy(captureMode = com.rawr.camera.model.CaptureMode.Video)
        val store = store()
        val applier = MemApplier(store, { sent += it }, {}, {})
        store.rememberBefore(slot())
        assertNull(applier.apply(slot(), video, looks, true))
        assertFalse(applier.off(video, looks, true))
        assertTrue(sent.isEmpty())
        assertNotNull(store.before.value)
    }

    /** The capture screen as it reads once [s] has been applied. */
    private fun stateOf(s: MemSlot) = state(
        s.exposureMode, s.shutterId, s.isoId, s.evId, s.wbMode, s.dng, s.jpeg, s.focusMode
    ).copy(whiteBalanceTemperatureK = s.wbTempK, whiteBalanceTint = s.wbTint)

    @Test fun backAfterAPlaceThatCouldNotBeAppliedExactlyStillReturnsToTheOriginalSettings() {
        val store = store()
        val applier = MemApplier(store, {}, {}, {})
        val noPriority = state(ExposureMode.Auto, evId = "ev:-3").let {
            it.copy(capabilities = it.capabilities.copy(supportedExposureModes = setOf(ExposureMode.Auto, ExposureMode.Manual)))
        }
        val one = slot("one", ExposureMode.ShutterPriority).copy(wbMode = WhiteBalanceMode.Auto, focusMode = FocusMode.Af, lookKey = "gone")
        val two = slot("two", ExposureMode.Manual).copy(isoId = "iso:3200")
        store.save(0, one); store.save(1, two)
        applier.apply(one, noPriority, looks, true)
        val original = store.before.value
        // The lens kept Auto, took EV 3, and has no such look: the screen reads as place one resolved here.
        val afterOne = noPriority.copy(
            exposureControl = noPriority.exposureControl.copy(requestedEvId = "ev:3"),
            dngEnabled = one.dng, jpegEnabled = one.jpeg
        )
        assertEquals(0, MemApplier.matching(store.slots, afterOne, looks, true))
        applier.apply(two, afterOne, looks, true)
        assertEquals(original, store.before.value)
    }

    @Test fun placesReadFromTheSettingsAreBoundedAndInRange() {
        val wild = slot("a very long name indeed").copy(wbTempK = -5, wbTint = 900, mfNormalized = 9f)
        val json = org.json.JSONObject(wild.toJson()).put("mf", 9e9).put("wbTempK", -5).put("wbTint", 900).toString()
        val read = MemSlot.fromJson(json)!!
        assertEquals(8, read.name.length)
        assertEquals(com.rawr.camera.model.WhiteBalanceMode.TEMP_MIN_K, read.wbTempK)
        assertEquals(com.rawr.camera.model.WhiteBalanceMode.TINT_MAX, read.wbTint)
        assertEquals(1f, read.mfNormalized)
        assertNull(MemSlot.fromJson(org.json.JSONObject(wild.toJson()).put("mf", "NaN").toString()))
        val many = org.json.JSONArray(List(40) { wild.toJson() }).toString()
        assertEquals(MemStore.COUNT, MemSlot.decodeAll(many).size)
    }

    @Test fun aNameIsCutBetweenLettersNotInsideAnEmoji() {
        val name = MemSlot.cleanName("ab😀😀😀😀😀😀😀😀")
        assertEquals(8, name.codePointCount(0, name.length))
        assertTrue(name.none { it.isHighSurrogate() && !name[name.indexOf(it) + 1].isLowSurrogate() })
        assertEquals("AB" + "😀".repeat(6), name)
    }

    @Test fun matchingComparesIdsAndOnlyWhatTheModeUses() {
        val a = MemSlot.capture(state(ExposureMode.Auto, "ss:1000000", "iso:50", "ev:3"), looks, true, "")
        val now = state(ExposureMode.Auto, "ss:66000000", "iso:1600", "ev:3")
        assertEquals(0, MemApplier.matching(listOf(a, null), now, looks, true))
        assertNull(MemApplier.matching(listOf(a), now.copy(dngEnabled = false), looks, true))
        assertNull(MemApplier.matching(listOf(a), state(ExposureMode.Auto, evId = "ev:-3"), looks, true))
        assertNull(MemApplier.matching(listOf(null), now, looks, true))
        // A relabelled lens (same ids) still matches.
        val relabelled = now.copy(
            capabilities = now.capabilities.copy(ev = DiscreteExposureCapability(
                ev.candidates.map { ExposureCandidate(it.id, "x" + it.displayLabel) }, emptySet(), ev.initialCandidateId))
        )
        assertNotNull(MemApplier.matching(listOf(a), relabelled, looks, true))
    }
}
