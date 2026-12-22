package com.rawr.camera.settings.preferences

import android.content.Context
import android.net.Uri
import androidx.test.core.app.ApplicationProvider
import com.rawr.camera.model.CaptureElement
import com.rawr.camera.settings.model.*
import java.io.File
import java.util.UUID
import kotlin.test.*
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/** Restoring in add mode: the backup brings only what the phone does not have, judged by content. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34])
class LibraryRestoreTest {
    private val app = ApplicationProvider.getApplicationContext<Context>()
    private val defaults = SettingsCatalog.initialState().values
    private val builtIn = listOf(LensProfile(name = "Main", cameraId = "0"))
    private val store = SettingsBackupStore(app, defaults) { builtIn }
    private val preset = AgxPreset.entries.first()
    private val valuesA = preset.defaults
    private val valuesB = AgxValues(preset.defaults.values.mapIndexed { i, v -> if (i == 0) v + 1f else v })
    private val cubeA = (listOf("LUT_3D_SIZE 2") + List(8) { "0 0 0" }).joinToString("\n")
    private val cubeB = (listOf("LUT_3D_SIZE 2") + List(7) { "0 0 0" } + "1 1 1").joinToString("\n")

    private fun export(values: SettingsValues, sections: Set<BackupSection>): Uri {
        val file = File(app.cacheDir, UUID.randomUUID().toString())
        file.outputStream().use { store.export(values, sections, it) }
        return Uri.fromFile(file)
    }

    private fun lut(id: String, name: String, cube: String): ImportedLutProfile {
        val path = "lut_profiles/files/$id.cube"
        File(app.filesDir, path).apply { parentFile!!.mkdirs() }.writeText(cube)
        return ImportedLutProfile(id, name, listOf(ImportedLutStage(id, "$name.cube", path)))
    }

    private fun cubeFiles() = File(app.filesDir, "lut_profiles/files").listFiles().orEmpty().size

    private fun restore(
        mine: SettingsValues, theirs: SettingsValues, sections: Set<BackupSection>, add: Boolean,
        sameModel: Boolean = true
    ): Pair<SettingsValues, RestoreReport> {
        val read = store.read(export(theirs, sections))
        val contents = if (sameModel) read else BackupContents(
            read.sections, read.values, read.lutFiles, read.dcpFiles,
            BackupInfo(2, null, null, "other", "Other", null, null, false, null, null), read.language
        )
        val prepared = store.prepare(contents, sections, add, mine)
        return prepared.merge(mine) to prepared.report
    }

    private val looks = setOf(BackupSection.Looks)

    @Test fun aLookIsTheSameByContentEvenWithAnotherIdAndName() {
        val mine = defaults.copy(agxLooks = listOf(AgxLook("a", "Warm", preset, valuesA)))
        val theirs = defaults.copy(agxLooks = listOf(AgxLook("zzz", "Warm (renamed)", preset, valuesA), AgxLook("c", "Cool", preset, valuesB)))
        val (result, report) = restore(mine, theirs, looks, add = true)
        assertEquals(listOf("Warm", "Cool"), result.agxLooks.map { it.name })
        assertEquals("a", result.agxLooks.first().id)
        assertEquals(1, report.added[BackupSection.Looks])
        assertEquals(1, report.skipped[BackupSection.Looks])
    }

    @Test fun aNewLookWithTakenNameOrIdGetsAUniqueOne() {
        val mine = defaults.copy(agxLooks = listOf(AgxLook("a", "Warm", preset, valuesA)))
        val theirs = defaults.copy(agxLooks = listOf(AgxLook("a", "Warm", preset, valuesB)))
        val (result, _) = restore(mine, theirs, looks, add = true)
        assertEquals(listOf("Warm", "Warm (2)"), result.agxLooks.map { it.name })
        assertEquals(2, result.agxLooks.map { it.id }.toSet().size)
    }

    @Test fun filmPresetsAreMatchedByTheirLook() {
        val look = com.rawr.camera.settings.model.FilmSimLook()
        val mine = defaults.copy(filmPresets = listOf(FilmPreset("m", "Mine", look)))
        val theirs = defaults.copy(filmPresets = listOf(
            FilmPreset("t", "Same look", look), FilmPreset("u", "Other", look.copy(film = look.film + 1))))
        val (result, report) = restore(mine, theirs, looks, add = true)
        assertEquals(listOf("Mine", "Other"), result.filmPresets.map { it.name })
        assertEquals(1, report.skipped[BackupSection.Looks])
    }

    @Test fun replacingStillReplacesTheWholeLibrary() {
        val mine = defaults.copy(agxLooks = listOf(AgxLook("a", "Warm", preset, valuesA)))
        val theirs = defaults.copy(agxLooks = listOf(AgxLook("c", "Cool", preset, valuesB)))
        val (result, report) = restore(mine, theirs, looks, add = false)
        assertEquals(listOf("Cool"), result.agxLooks.map { it.name })
        assertTrue(report.isEmpty)
    }

    @Test fun addingTheSameBackupAgainAddsNothing() {
        val theirs = defaults.copy(agxLooks = listOf(AgxLook("c", "Cool", preset, valuesB)))
        val (once, _) = restore(defaults, theirs, looks, add = true)
        val (twice, report) = restore(once, theirs, looks, add = true)
        assertEquals(once.agxLooks, twice.agxLooks)
        assertEquals(0, report.added[BackupSection.Looks])
    }

    @Test fun settingsSectionsStillReplaceWhileLibrariesAdd() {
        val mine = defaults.copy(selfTimer = SelfTimer.Off, agxLooks = listOf(AgxLook("a", "Warm", preset, valuesA)))
        val theirs = defaults.copy(selfTimer = SelfTimer.FiveSeconds, agxLooks = listOf(AgxLook("c", "Cool", preset, valuesB)))
        val (result, _) = restore(mine, theirs, setOf(BackupSection.Capture, BackupSection.Looks), add = true)
        assertEquals(SelfTimer.FiveSeconds, result.selfTimer)
        assertEquals(2, result.agxLooks.size)
    }

    @Test fun aLutIsTheSameByItsFileDataEvenWithAnotherIdAndName() {
        val mine = defaults.copy(userLutProfiles = listOf(lut("aaa", "Mine", cubeA)))
        val theirs = defaults.copy(userLutProfiles = listOf(lut("bbb", "Renamed copy", cubeA), lut("ccc", "Different", cubeB)))
        val before = cubeFiles()
        val (result, report) = restore(mine, theirs, setOf(BackupSection.Luts), add = true)
        assertEquals(listOf("Mine", "Different"), result.userLutProfiles.map { it.name })
        assertEquals(1, report.added[BackupSection.Luts])
        assertEquals(1, report.skipped[BackupSection.Luts])
        // Only the new LUT got a file of its own.
        assertEquals(before + 1, cubeFiles())
        assertTrue(result.userLutProfiles.all { File(app.filesDir, it.stages.single().relativePath).isFile })
    }

    @Test fun theSameCubeWithOtherGamutSettingsIsAnotherProfile() {
        val a = lut("aaa", "Mine", cubeA)
        val mine = defaults.copy(userLutProfiles = listOf(a))
        val theirs = defaults.copy(userLutProfiles = listOf(lut("bbb", "Mine", cubeA).copy(outputGamut = LutGamut.entries.last())))
        val (result, _) = restore(mine, theirs, setOf(BackupSection.Luts), add = true)
        assertEquals(listOf("Mine", "Mine (2)"), result.userLutProfiles.map { it.name })
    }

    @Test fun lensesAreMatchedByNameAndCameraAndAddedFromTheEffectiveList() {
        // This phone still uses the device defaults (no saved list); the backup adds one more lens.
        val theirs = defaults.copy(lensProfiles = builtIn + LensProfile(name = "Tele", cameraId = "2"))
        val (result, report) = restore(defaults, theirs, setOf(BackupSection.LensProfiles), add = true)
        assertEquals(listOf("Main", "Tele"), result.lensProfiles!!.map { it.name })
        assertEquals(1, report.added[BackupSection.LensProfiles])
        assertEquals(1, report.skipped[BackupSection.LensProfiles])
        assertTrue(result.lensProfiles!!.all { it.enabled })
    }

    @Test fun lensesFromAnotherPhoneComeInSwitchedOff() {
        val theirs = defaults.copy(lensProfiles = builtIn + LensProfile(name = "Tele", cameraId = "2"))
        val (result, _) = restore(defaults, theirs, setOf(BackupSection.LensProfiles), add = true, sameModel = false)
        assertTrue(result.lensProfiles!!.first { it.name == "Main" }.enabled)
        assertFalse(result.lensProfiles!!.first { it.name == "Tele" }.enabled)
    }

    @Test fun addingNothingNewLeavesTheDefaultLensListAlone() {
        val theirs = defaults.copy(lensProfiles = builtIn)
        val (result, report) = restore(defaults, theirs, setOf(BackupSection.LensProfiles), add = true)
        assertNull(result.lensProfiles)
        assertEquals(0, report.added[BackupSection.LensProfiles])
    }

    @Test fun aTunedLensWithTheSameNameAndCameraIsAnotherLensNotADuplicate() {
        val tuned = builtIn.first().copy(session = LensSession(cameraApi = "java"))
        val mine = defaults.copy(lensProfiles = builtIn)
        val (result, report) = restore(mine, defaults.copy(lensProfiles = listOf(tuned)),
            setOf(BackupSection.LensProfiles), add = true)
        assertEquals(listOf("Main", "Main (2)"), result.lensProfiles!!.map { it.name })
        assertEquals("java", result.lensProfiles!![1].session.cameraApi)
        assertEquals(1, report.added[BackupSection.LensProfiles])
    }

    @Test fun aRenamedCopyOfALensIsTheSameLens() {
        val theirs = defaults.copy(lensProfiles = listOf(builtIn.first().copy(name = "Other name")))
        val (result, report) = restore(defaults.copy(lensProfiles = builtIn), theirs,
            setOf(BackupSection.LensProfiles), add = true)
        assertEquals(listOf("Main"), result.lensProfiles!!.map { it.name })
        assertEquals(1, report.skipped[BackupSection.LensProfiles])
    }

    @Test fun discardingAPreparedRestoreRemovesTheLutFilesItInstalled() {
        val theirs = defaults.copy(userLutProfiles = listOf(lut("ddd", "New", cubeB)))
        val before = cubeFiles()
        val prepared = store.prepare(store.read(export(theirs, setOf(BackupSection.Luts))), setOf(BackupSection.Luts), add = true)
        assertEquals(before + 1, cubeFiles())
        // The restore failed after this point: nothing may stay behind.
        prepared.discard()
        assertEquals(before, cubeFiles())
    }

    @Test fun lookEngineLooksAreAddedNotDropped() {
        val mine = defaults
        val theirs = defaults.copy(lookLibrary = defaults.lookLibrary.add("Warm", LookSettings(chroma = 20f), "w1"))
        val (result, report) = restore(mine, theirs, looks, add = true)
        assertEquals("Warm", result.lookLibrary.looks.last().name)
        assertEquals(1, report.added[BackupSection.Looks])
        // The same backup again: nothing new.
        val (again, second) = restore(result, theirs, looks, add = true)
        assertEquals(result.lookLibrary.looks.size, again.lookLibrary.looks.size)
        assertEquals(0, second.added[BackupSection.Looks])
    }

    @Test fun aLookFollowsItsLutToTheIdItHasHere() {
        val mine = defaults.copy(userLutProfiles = listOf(lut("here", "Mine", cubeA)))
        val theirs = defaults.copy(
            userLutProfiles = listOf(lut("there", "Theirs", cubeA), lut("new", "New", cubeB)),
            lookLibrary = defaults.lookLibrary
                .add("Uses A", LookSettings(lookLutId = "there"), "l1")
                .add("Uses B", LookSettings(tonemap = LookTonemap.TechnicalLut, technicalLutId = "new"), "l2")
        )
        val (result, _) = restore(mine, theirs, setOf(BackupSection.Looks, BackupSection.Luts), add = true)
        assertEquals("here", result.lookLibrary.looks.first { it.name == "Uses A" }.look.lookLutId)
        val b = result.lookLibrary.looks.first { it.name == "Uses B" }.look.technicalLutId
        assertTrue(result.userLutProfiles.any { it.id == b })
    }

    @Test fun theWorkingLookTravelsWithTheLooksSection() {
        assertEquals(BackupSection.Looks, BackupSection.sectionOf("look_engine_look_v1"))
        assertEquals(BackupSection.Looks, BackupSection.sectionOf("experimental_look_engine_enabled"))
    }
}
