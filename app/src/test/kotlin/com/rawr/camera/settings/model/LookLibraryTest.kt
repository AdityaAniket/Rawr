package com.rawr.camera.settings.model

import com.rawr.camera.settings.architecture.*
import com.rawr.camera.settings.fixtures.SettingsFixtures
import com.rawr.camera.settings.preferences.ImportedLook
import com.rawr.camera.settings.preferences.LookFileCodec
import org.json.JSONArray
import kotlin.test.*

class LookLibraryTest {
    private fun base() = SettingsFixtures.initialState().values
    private val soft = LookSettings(tonemap = LookTonemap.Sigmoid, sigmoidContrast = 1.2f)

    @Test fun aFreshLibraryHasTheTwoBuiltIns() {
        val lib = LookLibrary()
        assertEquals(listOf("RAWR NTRL", "AgX RAWR"), lib.looks.map { it.name })
        assertTrue(lib.looks.all { it.builtIn && it.enabled })
        assertEquals(BuiltInLooks.NTRL_ID, lib.resolve(null).id)
        assertEquals(LookTonemap.AgX, BuiltInLooks.AgxRawr.look.tonemap)
        assertEquals(AgxPreset.Rawr, BuiltInLooks.AgxRawr.look.agx?.preset)
    }

    @Test fun addDuplicateRenameKeepNamesUnique() {
        var lib = LookLibrary().add("Soft evening", soft, "a").add("Soft evening", soft, "b")
        assertEquals(listOf("Soft evening", "Soft evening 2"), lib.looks.drop(2).map { it.name })
        lib = lib.duplicate("a", "c")
        assertEquals(listOf("a", "c", "b"), lib.looks.drop(2).map { it.id })  // right after the original
        assertEquals("Soft evening copy", lib.byId("c")?.name)
        lib = lib.rename("c", "soft evening")  // another look has it (case does not matter)
        assertEquals("soft evening 3", lib.byId("c")?.name)
        assertEquals(lib, lib.rename("c", "  "))  // blank changes nothing
        assertEquals("RAWR NTRL copy", LookLibrary().duplicate(BuiltInLooks.NTRL_ID, "d").byId("d")?.name)
    }

    @Test fun builtInsCannotBeEditedRenamedOrDeleted() {
        val lib = LookLibrary()
        assertEquals(lib, lib.save(BuiltInLooks.NTRL_ID, soft))
        assertEquals(lib, lib.rename(BuiltInLooks.NTRL_ID, "Mine"))
        assertEquals(lib, lib.delete(BuiltInLooks.AGX_RAWR_ID))
        assertFalse(lib.setEnabled(BuiltInLooks.AGX_RAWR_ID, false).byId(BuiltInLooks.AGX_RAWR_ID)!!.enabled)  // hidden is fine
    }

    @Test fun ownLooksCanBeSavedAndDeleted() {
        val lib = LookLibrary().add("Mine", soft, "a")
        assertEquals(soft, lib.save("a", soft).byId("a")?.look)
        assertNull(lib.delete("a").byId("a"))
        assertEquals(lib, lib.delete("nope"))
    }

    @Test fun theLastShownLookCannotBeHidden() {
        var lib = LookLibrary().add("Mine", soft, "a")
        lib = lib.setEnabled(BuiltInLooks.NTRL_ID, false).setEnabled(BuiltInLooks.AGX_RAWR_ID, false)
        assertEquals(listOf("a"), lib.enabled.map { it.id })
        assertEquals(lib, lib.setEnabled("a", false))
        assertEquals(lib, lib.delete("a"))  // deleting it would leave nothing shown
    }

    @Test fun moveReordersAndIgnoresOutOfRange() {
        val lib = LookLibrary().add("A", soft, "a").add("B", soft, "b")
        assertEquals(listOf("a", BuiltInLooks.NTRL_ID, BuiltInLooks.AGX_RAWR_ID, "b"), lib.move(2, 0).looks.map { it.id })
        assertEquals(lib, lib.move(0, 9))
        assertEquals(lib, lib.move(1, 1))
    }

    @Test fun theLookInUseFallsBackToTheFirstShownOne() {
        val lib = LookLibrary().add("A", soft, "a").setEnabled(BuiltInLooks.NTRL_ID, false)
        assertEquals("a", lib.resolve("a").id)
        assertEquals(BuiltInLooks.AGX_RAWR_ID, lib.resolve(BuiltInLooks.NTRL_ID).id)  // hidden
        assertEquals(BuiltInLooks.AGX_RAWR_ID, lib.resolve("gone").id)
    }

    @Test fun theLibraryRoundTripsThroughJsonAndTakesBuiltInsFromCode() {
        val lib = LookLibrary().add("Mine", soft, "a").setEnabled(BuiltInLooks.AGX_RAWR_ID, false).move(2, 0)
        val back = LookLibrary.fromJson(JSONArray(lib.toJson().toString()))
        assertEquals(lib, back)
        // A built-in stores no settings: an app update that changes them reaches every install.
        assertFalse(lib.toJson().getJSONObject(1).has("look"))
        // Damaged entries are dropped and a missing built-in comes back.
        val damaged = JSONArray("""[{"id":"x"},{"id":"a","name":"Ok","look":{"tonemap":"Sigmoid"}},7]""")
        assertEquals(listOf("a", BuiltInLooks.NTRL_ID, BuiltInLooks.AGX_RAWR_ID), LookLibrary.fromJson(damaged).looks.map { it.id })
        assertEquals(LookLibrary(), LookLibrary.fromJson(null))
    }

    @Test fun anEngineLookKeepsItsAgxControlsAndVideoSwitch() {
        val agx = AgxLookData(AgxPreset.Default, AgxPreset.Default.defaults.with(AgxParameter.Contrast, 2.5f))
        val look = LookSettings(tonemap = LookTonemap.AgX, agx = agx, localToneInVideo = false, dehazeInVideo = false)
        val back = LookSettings.fromJson(org.json.JSONObject(look.toJson().toString()))
        assertEquals(look, back)
        assertTrue(LookSettings.fromJson(org.json.JSONObject("{}")).dehazeInVideo)
    }

    @Test fun spatialToolsFollowTheVideoSwitchOnlyInVideo() {
        val look = LookSettings(dehazeOn = true, localToneInVideo = false, dehazeInVideo = false)
        val photo = base().copy(look = look, lookEngineEnabled = true, captureModeId = "photo")
        val video = photo.copy(captureModeId = "video")
        assertTrue(photo.effectiveLookForMode().localToneOn && photo.effectiveLookForMode().dehazeOn)
        assertFalse(video.effectiveLookForMode().localToneOn || video.effectiveLookForMode().dehazeOn)
        assertTrue(video.copy(look = look.copy(dehazeInVideo = true)).effectiveLookForMode().dehazeOn)
    }

    @Test fun aLookFileHoldsTheWholeLookAndOldFilesStillImport() {
        val look = soft.copy(vibrance = 12f, localToneTarget = 9f)
        val file = LookFileCodec.exportLook("Soft evening", look)
        val imported = LookFileCodec.import(file) as ImportedLook.Look
        assertEquals("Soft evening", imported.name)
        assertEquals(look, imported.look)
        // A version 1 AgX file becomes an AgX look.
        val v1 = LookFileCodec.exportAgx(AgxLook("i", "Punchy mine", AgxPreset.BlenderPunchy, AgxPreset.BlenderPunchy.defaults))
        val old = LookFileCodec.import(v1)
        val asLook = old.toLookSettings()!!
        assertEquals(LookTonemap.AgX, asLook.tonemap)
        assertEquals(AgxPreset.BlenderPunchy, asLook.agx?.preset)
        assertFailsWith<IllegalArgumentException> { LookFileCodec.import("""{"format":"rawr-look","version":3}""") }
    }

    // ---- the settings the library lives in ----

    private fun controller(values: SettingsValues = SettingsFixtures.initialState().values.copy(lookEngineEnabled = true)) =
        PersistentSettingsController(SettingsFixtures.initialState().let { it.copy(values = values) })

    @Test fun existingSettingsLandOnABuiltInOrBecomeTheUsersOwnLook() {
        val ntrl = base().copy(lookEngineEnabled = true).withLookLibraryReady()
        assertEquals(BuiltInLooks.NTRL_ID, ntrl.activeLookId)
        assertEquals(2, ntrl.lookLibrary.looks.size)
        val custom = base().copy(lookEngineEnabled = true, look = soft).withLookLibraryReady()
        assertEquals("My Sigmoid", custom.activeSavedLook()?.name)
        assertEquals(soft, custom.activeSavedLook()?.look)
        assertEquals(soft, custom.effectiveLook())  // the picture does not change
        assertFalse(custom.isLookModified())
        // An install that never used the look engine is left alone.
        assertNull(base().withLookLibraryReady().activeLookId)
        // An AgX setup from before becomes AgX with its own controls.
        val agx = base().copy(lookEngineEnabled = true, colorRenderProfile = ColorRenderProfile.AgX, agxPreset = AgxPreset.Default)
        assertEquals("My AgX", agx.withLookLibraryReady().activeSavedLook()?.name)
        assertEquals(AgxPreset.Default, agx.withLookLibraryReady().regularAgxPreset())
        // Exactly the shipped AgX RAWR look lands on the built-in.
        val rawr = base().copy(lookEngineEnabled = true, colorRenderProfile = ColorRenderProfile.AgX, agxPreset = AgxPreset.Rawr)
        assertEquals(BuiltInLooks.AGX_RAWR_ID, rawr.withLookLibraryReady().activeLookId)
    }

    @Test fun tweakSaveRevertAndSaveAsNew() {
        val c = controller()
        c.dispatch(SelectLook(BuiltInLooks.NTRL_ID))
        c.dispatch(SetLook(soft))  // a tweak
        assertTrue(c.state.value.values.isLookModified())
        c.dispatch(SaveActiveLook)  // a built-in cannot take it
        assertEquals(LookSettings(), c.state.value.values.lookLibrary.byId(BuiltInLooks.NTRL_ID)?.look)
        c.dispatch(SaveLookAsNew("Soft evening"))
        val v = c.state.value.values
        assertEquals("Soft evening", v.activeSavedLook()?.name)
        assertFalse(v.isLookModified())
        c.dispatch(SetLook(soft.copy(vibrance = 30f)))
        assertTrue(c.state.value.values.isLookModified())
        c.dispatch(RevertLook)
        assertEquals(soft, c.state.value.values.effectiveLook())
        c.dispatch(SetLook(soft.copy(vibrance = 30f)))
        c.dispatch(SaveActiveLook)
        assertEquals(30f, c.state.value.values.activeSavedLook()?.look?.vibrance)
        assertFalse(c.state.value.values.isLookModified())
    }

    @Test fun switchingLookDropsTweaksAndHidingTheLookInUseMovesOn() {
        val c = controller()
        c.dispatch(SelectLook(BuiltInLooks.NTRL_ID))
        c.dispatch(SetLook(soft))
        c.dispatch(SelectLook(BuiltInLooks.AGX_RAWR_ID))
        assertEquals(LookTonemap.AgX, c.state.value.values.effectiveLook().tonemap)
        c.dispatch(SetLookEnabled(BuiltInLooks.AGX_RAWR_ID, false))  // the look in use is hidden
        assertEquals(BuiltInLooks.NTRL_ID, c.state.value.values.activeLookId)
        assertEquals(LookSettings(), c.state.value.values.effectiveLook())
        c.dispatch(AddLookToLibrary("From a file", soft))
        c.dispatch(DeleteLook(c.state.value.values.lookLibrary.looks.last().id))
        assertEquals(2, c.state.value.values.lookLibrary.looks.size)
    }

    @Test fun agxEditsGoIntoTheLookNotIntoTheAppsOwnAgxSettings() {
        val c = controller()
        c.dispatch(SelectLook(BuiltInLooks.AGX_RAWR_ID))
        c.dispatch(SetAgxValue(AgxParameter.Contrast, 3.3f))
        val v = c.state.value.values
        assertEquals(3.3f, v.activeAgxValues().valueOf(AgxParameter.Contrast), 1e-6f)
        assertTrue(v.isLookModified())
        assertEquals(AgxPreset.Rawr.defaults, v.agxValuesFor(AgxPreset.Rawr))  // the app's own settings are untouched
        c.dispatch(SetAgxPreset(AgxPreset.Default))  // a starting point
        assertEquals(AgxPreset.Default.defaults, c.state.value.values.activeAgxValues())
        c.dispatch(RevertLook)
        assertEquals(AgxPreset.Rawr.defaults, c.state.value.values.activeAgxValues())
    }

    @Test fun referencePicturesAreOneListForEveryLookAndStayOnThePhone() {
        val a = LookReference("rextone-1", "IMG_1.dng")
        val b = LookReference("rextone-2", "IMG_2.dng")
        val c = controller()
        assertEquals(emptyList(), c.state.value.values.rextoneReferences)  // empty = the chart
        c.dispatch(SetRextoneReferences(listOf(a, b, a, LookReference("", "x"))))  // duplicates and blanks are dropped
        assertEquals(listOf(a, b), c.state.value.values.rextoneReferences)
        // Switching, saving and deleting looks leave the list alone.
        c.dispatch(SaveLookAsNew("Mine"))
        c.dispatch(DeleteLook(c.state.value.values.activeLookId!!))
        assertEquals(listOf(a, b), c.state.value.values.rextoneReferences)
        // Stored as JSON, capped, and never part of a backup.
        val json = c.state.value.values.rextoneReferences.toJson()
        assertEquals(listOf(a, b), rextoneReferencesFromJson(JSONArray(json.toString())))
        assertEquals(LookReference.MAX, LookReference.tidy((0 until 40).map { LookReference("u$it", "n") }).size)
        assertTrue(com.rawr.camera.settings.preferences.SettingsBackupStore.isDeviceLocal("rextone_references_v1"))
    }

    /** Rawr 17U fork: RAWR 17U LUMA, on the 17 Ultra only. */
    @Test
    fun rawr17UIsNtrlThatFollowsTheLight() {
        assertEquals(LookSettings(), BuiltInLooks.Rawr17U.look.copy(daylight = false))
        assertEquals(listOf("RAWR NTRL", "RAWR 17U LUMA", "AgX RAWR"), BuiltInLooks.forPhone(true).map { it.name })
        assertEquals(listOf("RAWR NTRL", "AgX RAWR"), BuiltInLooks.forPhone(false).map { it.name })
        assertTrue(LookSettings.fromJson(BuiltInLooks.Rawr17U.look.toJson()).daylight)
        assertFalse(LookSettings.fromJson(LookSettings().toJson()).daylight)
    }

    @Test
    fun aListFromBeforeRawr17UGetsItBesideNtrl() {
        val mine = SavedLook("a", "Mine", soft)
        val read = listOf(mine, BuiltInLooks.Ntrl, BuiltInLooks.AgxRawr)
        val placed = LookLibrary.placedAfterNtrl(read + BuiltInLooks.Rawr17U, read)
        assertEquals(listOf("a", BuiltInLooks.NTRL_ID, BuiltInLooks.RAWR_17U_ID, BuiltInLooks.AGX_RAWR_ID), placed.map { it.id })
        // Once in the saved list it stays where the user put it.
        val moved = listOf(BuiltInLooks.Rawr17U) + read
        assertEquals(moved, LookLibrary.placedAfterNtrl(moved, moved))
    }
}
