package com.rawr.camera.settings.model

import com.rawr.camera.model.CaptureUiState
import com.rawr.camera.settings.architecture.*
import com.rawr.camera.settings.fixtures.SettingsFixtures
import org.json.JSONObject
import kotlin.test.*

class LookFilmTest {
    private fun engineOn() = SettingsFixtures.initialState().values.copy(lookEngineEnabled = true).withLookLibraryReady()
    private fun engineOff() = SettingsFixtures.initialState().values

    @Test fun filmOnEditsTheLookAndLeavesTheGlobalSettingAlone() {
        val v = engineOn()
        val on = v.withFilmOn(true)
        assertTrue(on.filmOn())
        assertTrue(on.effectiveLook().filmOn)
        assertFalse(on.filmSimEnabled)
        assertTrue(on.isLookModified())
        assertFalse(v.isLookModified())
    }

    @Test fun withoutTheEngineFilmStaysTheGlobalSetting() {
        val on = engineOff().withFilmOn(true)
        assertTrue(on.filmSimEnabled)
        assertTrue(on.filmOn())
        assertNull(on.look)
    }

    @Test fun filmControlsEditTheLooksFilm() {
        val v = engineOn().withFilmOn(true)
        val edited = v.withFilmNumeric(SetFilmSimNumericValue(FilmSimNumericParameter.GrainAmount, 0.7f))
        assertEquals(0.7f, edited.filmValues().grainAmount, 1e-6f)
        assertEquals(edited.effectiveLook().film, edited.filmValues())
        assertEquals(v.filmSimLook, edited.filmSimLook)  // the global film settings did not move
    }

    @Test fun aCaptureUsesTheLooksFilmThroughLookResolved() {
        val edited = engineOn().withFilmOn(true)
            .withFilmNumeric(SetFilmSimNumericValue(FilmSimNumericParameter.GrainAmount, 0.7f))
        val snapshot = edited.lookResolved()
        assertTrue(snapshot.filmSimEnabled)
        assertEquals(edited.filmValues(), snapshot.filmSimLook)
    }

    @Test fun theCaptureButtonFollowsAndEditsTheLook() {
        val v = engineOn()
        assertFalse(v.capturePreferences().filmSimEnabled)
        val on = v.withFilmOn(true)
        assertTrue(on.capturePreferences().filmSimEnabled)
        val before = CaptureUiState(com.rawr.camera.fixtures.CaptureFixtures.baseline()); val after = before.copy(filmSimEnabled = true)
        val toggled = v.withCapturePreferenceChanges(before, after)
        assertTrue(toggled.effectiveLook().filmOn)
        assertFalse(toggled.filmSimEnabled)
        // Changing nothing about film leaves it where it was.
        assertTrue(on.withCapturePreferenceChanges(before, before.copy(grid = before.grid)).effectiveLook().filmOn)
    }

    @Test fun filmIsKeptInTheLookFile() {
        val look = LookSettings(filmOn = true, filmPresetId = "x",
            film = FilmFactoryPresets.baseLook.copy(grainAmount = 0.42f))
        val back = LookSettings.fromJson(JSONObject(look.toJson().toString()))
        assertEquals(look, back)
        assertFalse(LookSettings().toJson().has("film"))  // a look without film stays small
        assertEquals(LookSettings(), LookSettings.fromJson(JSONObject(LookSettings().toJson().toString())))
    }

    @Test fun switchingFilmOffKeepsItsValues() {
        val v = engineOn().withFilmOn(true)
            .withFilmNumeric(SetFilmSimNumericValue(FilmSimNumericParameter.GrainAmount, 0.7f))
        val off = v.withFilmOn(false)
        assertFalse(off.filmOn())
        assertEquals(0.7f, off.filmValues().grainAmount, 1e-6f)
    }

    @Test fun existingFilmSettingsMoveIntoTheLook() {
        val v = engineOff().copy(filmSimEnabled = true, selectedFilmPresetId = "p",
            filmSimLook = FilmFactoryPresets.baseLook.copy(grainAmount = 0.3f))
        val migrated = v.copy(lookEngineEnabled = true).withLookLibraryReady()
        assertTrue(migrated.effectiveLook().filmOn)
        assertEquals(0.3f, migrated.filmValues().grainAmount, 1e-6f)
        assertEquals("p", migrated.filmPresetId())
        assertEquals("My film", migrated.activeSavedLook()?.name)
        // Film switched off in the old settings does not turn a plain look into a custom one.
        val plain = engineOff().copy(filmSimLook = FilmFactoryPresets.baseLook.copy(grainAmount = 0.3f))
            .copy(lookEngineEnabled = true).withLookLibraryReady()
        assertEquals(BuiltInLooks.NTRL_ID, plain.activeLookId)
    }

    /** Rawr 17U fork: with Rextone on, only the presets worked: every other card wrote the fields the engine does not read. */
    @Test fun filmSheetCardsEditTheLooksFilmWithAndWithoutTheEngine() {
        val edits = listOf<(FilmSimLook) -> FilmSimLook>(
            { it.withDiscrete(SetFilmSimDiscreteValue(FilmSimDiscreteField.Film, 9)) },
            { it.withDiscrete(SetFilmSimDiscreteValue(FilmSimDiscreteField.Paper, 4)) },
            { it.copy(cameraDiffusionEnabled = true, cameraDiffusionStrength = 2f) },
            { it.copy(grainEnabled = true, grainAmount = 2f) },
            { it.copy(halationEnabled = true, halationAmount = 4f) }
        )
        for (v in listOf(engineOn().withFilmOn(true), engineOff().withFilmOn(true))) edits.forEach { edit ->
            val next = v.withFilmLook(edit)
            assertEquals(edit(v.filmValues()), next.filmValues())
            assertEquals(next.filmValues(), next.lookResolved().filmSimLook)  // what the photo is taken with
            assertTrue(next.filmOn())
        }
    }

    /** Rawr 17U fork: OWN LOOK for a lens kept only the fields the engine does not read. */
    @Test fun aLensKeepsItsOwnLookWithTheEngineOn() {
        val main = engineOn().copy(lastLensId = "1x")
        val tele = main.withLensSelected("4.3x").withOwnLookForActiveLens(true)
            .withFilmOn(true).withFilmLook { it.copy(grainEnabled = true, grainAmount = 2f) }
        val back = tele.withLensSelected("1x")
        assertEquals(main.effectiveLook(), back.effectiveLook())
        assertFalse(back.filmOn())
        val again = back.withLensSelected("4.3x")
        assertEquals(tele.effectiveLook(), again.effectiveLook())
        assertTrue(again.filmOn())
        // Lenses without their own look share the one in use.
        val shared = back.withFilmOn(true)
        assertTrue(shared.withLensSelected("0.6x").filmOn())
        // A lens look saved before the engine was on leaves the look in use.
        val old = back.copy(lookByLens = back.lookByLens.mapValues { it.value.copy(look = null, activeLookId = null) })
        assertEquals(old.effectiveLook(), old.withLensSelected("4.3x").effectiveLook())
    }

    /**
     * Rawr 17U fork: with the look engine on these fields are not what renders, so code outside the settings model
     * goes through filmValues() / filmOn() / filmPresetId() and withFilmEdit. Allowed: photos, which are taken from
     * lookResolved(), and the photo editor's own recipe.
     */
    @Test fun nothingElseTouchesTheFilmFieldsBehindTheLookEngine() {
        val root = listOf("src/main/kotlin/com/rawr/camera", "app/src/main/kotlin/com/rawr/camera").map { java.io.File(it) }
            .first { it.isDirectory }
        val allowed = setOf("StillCaptureCoordinator.kt", "RendererRecipe.kt")
        val fields = Regex("""(filmSimLook|selectedFilmPresetId)\s*=[^=]|[sS]ettings(Values)?(\.value)?\.(filmSimLook|filmSimEnabled|selectedFilmPresetId)|current\.filmSim""")
        val found = root.walkTopDown().filter { it.extension == "kt" && it.name !in allowed }
            .filterNot { it.path.replace('\\', '/').contains("/settings/") }
            .flatMap { f -> f.readLines().mapIndexedNotNull { i, line -> if (fields.containsMatchIn(line)) "${f.name}:${i + 1}: ${line.trim()}" else null } }
            .toList()
        assertEquals(emptyList(), found)
    }
}
