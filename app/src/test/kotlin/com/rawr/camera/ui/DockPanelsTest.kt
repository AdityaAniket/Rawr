package com.rawr.camera.ui

import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.material3.Text
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.doubleClick
import androidx.compose.ui.test.junit4.createComposeRule
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performTouchInput
import androidx.compose.ui.unit.dp
import com.rawr.camera.architecture.ScrubTone
import com.rawr.camera.architecture.SetRenderExposureTenths
import com.rawr.camera.model.CaptureUiState
import com.rawr.camera.model.LensCapability
import com.rawr.camera.model.LensFilter
import com.rawr.camera.model.RenderProfileQuickState
import com.rawr.camera.model.ToneParameter
import com.rawr.camera.model.toFilmSimQuickState
import com.rawr.camera.registerComposeTestActivity
import org.junit.After
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import kotlin.test.assertEquals
import kotlin.test.assertTrue

/** Rawr 17U fork: the dock's panels (options, LOOK) and a key dragged with EDIT. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], qualifiers = "w408dp-h880dp")
class DockPanelsTest {
    init { registerComposeTestActivity() }

    @get:Rule val compose = createComposeRule()

    @After fun tidy() { DockLayout.editing = false }

    @Test fun theKeysFillEvenRows() {
        assertEquals(listOf(4, 4, 4), panelRows(12, 4))
        assertEquals(listOf(4, 3, 3), panelRows(10, 4))
        assertEquals(listOf(4, 3, 3, 3), panelRows(13, 4))
        assertEquals(emptyList(), panelRows(0, 4))
    }

    @Test fun framesFillUpToTheFinger() {
        assertEquals(1, framesAt(-5f, 300f, 30))
        assertEquals(15, framesAt(145f, 300f, 30))
        assertEquals(30, framesAt(400f, 300f, 30))
        assertEquals(2, framesAt(150f, 300f, 3))
    }

    @Test fun framesByTapSlideAndDoubleTap() {
        DockLayout.useForTests(0)
        var frames by mutableIntStateOf(25)
        val sets = mutableListOf<Int>()
        compose.setContent { CaptureTheme { FramesKey(frames, 30, 17, true) { frames = it; sets += it } } }
        val key = compose.onNodeWithTag("quick_panel_frames")
        key.performTouchInput { down(Offset(width * .98f, centerY)); up() }
        assertEquals(30, frames)
        compose.mainClock.advanceTimeBy(1_000)
        sets.clear()
        key.performTouchInput { down(Offset(width * .9f, centerY)); repeat(8) { moveBy(Offset(-width * .1f, 0f)) }; up() }
        assertTrue(frames in 2..5, "frames $frames")
        assertEquals(1, sets.size)  // saved once, when let go
        compose.mainClock.advanceTimeBy(1_000)
        key.performTouchInput { doubleClick(Offset(width * .5f, centerY)) }
        assertEquals(17, frames)
        val before = sets.size
        key.performTouchInput { down(center); moveBy(Offset(0f, 60f)); moveBy(Offset(0f, 60f)); up() }
        assertEquals(before, sets.size)  // a swipe down is the panel's
    }

    @Test fun lookValuesDragInPlaceAndOpenTheRuler() {
        DockLayout.useForTests(0)
        var state by mutableStateOf(CaptureUiState(com.rawr.camera.fixtures.CaptureFixtures.baseline()))
        compose.setContent {
            CaptureTheme {
                Box(Modifier.fillMaxSize().padding(top = 300.dp)) {
                    LookPanel(RenderProfileQuickState(), state, {}, { a ->
                        if (a is ScrubTone && a.target == ToneParameter.Contrast) state = state.copy(contrast = state.contrast + a.delta)
                        if (a is SetRenderExposureTenths) state = state.copy(renderExposureTenths = a.tenths)
                    }, {}, Modifier.fillMaxWidth())
                }
            }
        }
        val contrast = compose.onNodeWithTag("look_value_contrast")
        contrast.performTouchInput { down(center); repeat(6) { moveBy(Offset(width / 6f, 0f)) }; up() }
        assertTrue(state.contrast > 5, "contrast ${state.contrast}")
        compose.waitForIdle()
        contrast.performTouchInput { doubleClick() }
        compose.waitForIdle()
        assertEquals(0, state.contrast)
        compose.onNodeWithTag("look_value_renderExposure").performClick()
        compose.mainClock.advanceTimeBy(500)  // no second tap came
        compose.waitForIdle()
        compose.onNodeWithTag("tune_ruler").assertIsDisplayed()
        compose.onNodeWithTag("look_panel").assertDoesNotExist()
        compose.mainClock.advanceTimeBy(5_000)
        compose.waitForIdle()
        compose.onNodeWithTag("look_panel").assertIsDisplayed()
    }

    @Test fun aKeyDraggedWithEditTakesTheNewPlaceWhenLetGo() {
        DockLayout.useForTests(0)
        DockLayout.editing = true
        val all = listOf("a", "b", "c", "d")
        compose.setContent {
            CaptureTheme {
                Box(Modifier.fillMaxSize()) {
                    val shown = DockLayout.ordered("photo", "testrow", all) { it }
                    Row(Modifier.fillMaxWidth().height(48.dp).align(Alignment.Center)) {
                        shown.forEach { id -> key(id) {
                            DockEditable("photo", "testrow", id, shown, Modifier.weight(1f).height(48.dp)) { Text(id, Modifier.testTag("cell_$id")) }
                        } }
                    }
                    DockDragOverlay()
                }
            }
        }
        fun order() = DockLayout.ordered("photo", "testrow", all) { it }
        val cell = compose.onNodeWithTag("cell_a", useUnmergedTree = true)
        cell.performTouchInput {
            down(center)
            advanceEventTime(viewConfiguration.longPressTimeoutMillis + 100)
            repeat(10) { moveBy(Offset(21.dp.toPx(), 0f)) }
        }
        compose.waitForIdle()
        assertEquals(all, order())  // nothing moves in the rows until it is let go
        cell.performTouchInput { up() }
        compose.waitForIdle()
        assertEquals(listOf("b", "c", "a", "d"), order())
    }

    @Test fun placesOfARow() {
        // 40, 60 and 50 wide, 2 between them.
        val row = listOf(Rect(0f, 0f, 40f, 30f), Rect(42f, 0f, 102f, 30f), Rect(104f, 0f, 154f, 30f))
        assertEquals(0, DragSlots.nearest(row, Offset(30f, 200f)))
        assertEquals(Offset(-42f, 0f), DragSlots.shift(row, 0, 2, 1))
        assertEquals(Offset(-42f, 0f), DragSlots.shift(row, 0, 2, 2))
        assertEquals(Offset(114f, 0f), DragSlots.landing(row, 0, 2))
        assertEquals(Offset(52f, 0f), DragSlots.shift(row, 2, 0, 1))
        assertEquals(Offset(-104f, 0f), DragSlots.landing(row, 2, 0))
        assertEquals(Offset.Zero, DragSlots.shift(row, 1, 2, 0))
        assertEquals(3, DragSlots.insertion(row, Offset(150f, 0f)))
        assertEquals(0, DragSlots.insertion(row, Offset(5f, 0f)))
        // The row laid out the other way round: the same, mirrored.
        val back = row.map { Rect(-it.right, 0f, -it.left, 30f) }
        assertEquals(Offset(42f, 0f), DragSlots.shift(back, 0, 2, 1))
        assertEquals(Offset(-114f, 0f), DragSlots.landing(back, 0, 2))
        assertEquals(3, DragSlots.insertion(back, Offset(-150f, 0f)))
    }

    @Test fun aButtonHoldsWhatItsFilterLetsThrough() {
        fun lens(id: String, group: String) = LensCapability(id, id, group, "", group)
        val lenses = listOf(lens("1x Normal", "main"), lens("1x 50MP", "main"), lens("Tele Normal", "tele"), lens("Tele DCG", "tele"))
        assertEquals(lenses, lensesInFilter(lenses, emptyMap(), "1x Normal"))
        assertEquals(listOf("1x 50MP", "Tele DCG"),
            lensesInFilter(lenses, mapOf("main" to LensFilter.FullRes, "tele" to LensFilter.DgAll), "1x 50MP").map { it.id })
        // The one in use stays until the switch is done.
        assertEquals(3, lensesInFilter(lenses, mapOf("main" to LensFilter.FullRes, "tele" to LensFilter.DgAll), "1x Normal").size)
    }

    @Test fun sixLensesBesideThePictureTakeTwoRowsOfThree() {
        DockLayout.useForTests(0)
        val names = listOf("0.6x Normal", "1x Normal", "2x ISZ", "3.2x Normal", "8.6x ISZ", "Front Normal")
        val base = com.rawr.camera.fixtures.CaptureFixtures.baseline()
        val state = CaptureUiState(base.copy(lenses = names.map { LensCapability(it, it, "1", "", it) })).copy(selectedLensId = names[1])
        PanelPlace.sideways = true
        try {
            compose.setContent {
                CaptureTheme {
                    androidx.compose.runtime.CompositionLocalProvider(LocalLensRows provides true) {
                        Box(Modifier.width(237.dp)) { LensGroupSelector(state, {}, Modifier) }
                    }
                }
            }
            val at = names.map { compose.onNodeWithTag(CaptureTestTags.lens(it)).fetchSemanticsNode().boundsInRoot }
            assertEquals(listOf(at[0].top, at[0].top, at[0].top), at.take(3).map { it.top })
            assertTrue(at.drop(3).all { it.top == at[3].top && it.top >= at[0].bottom }, "$at")
            assertEquals(listOf(at[0].left, at[1].left, at[2].left), at.drop(3).map { it.left })
            assertTrue(at.all { it.right <= with(compose.density) { 237.dp.toPx() } + 1f }, "$at")
        } finally { PanelPlace.sideways = false }
    }

    @Test fun theLensFilterClosesOncePicked() {
        DockLayout.useForTests(0)
        val lenses = listOf("1x Normal" to "main", "1x DCG" to "main", "1x 50MP" to "main", "1x 50MP Q" to "main", "Tele Normal" to "tele", "Tele DCG" to "tele")
            .map { (id, group) -> LensCapability(id, id, group, "", group) }
        val base = com.rawr.camera.fixtures.CaptureFixtures.baseline()
        var state by mutableStateOf(CaptureUiState(base.copy(lenses = lenses)).copy(selectedLensId = "1x Normal"))
        var closed = 0
        LensFilterStore.clear(androidx.test.core.app.ApplicationProvider.getApplicationContext())
        compose.setContent {
            CaptureTheme {
                Box(Modifier.fillMaxSize().padding(top = 300.dp)) {
                    LensFilterPanel(state, { action ->
                        if (action is com.rawr.camera.architecture.SelectLens) state = state.copy(selectedLensId = action.id)
                    }, locked = false, onClose = { closed++ })
                }
            }
        }
        fun tap(tag: String) { compose.onNodeWithTag(tag).performClick(); compose.waitForIdle() }
        tap("lens_filter_FullRes")
        assertEquals(0, closed)  // which one is still to be picked
        tap("lens_filter_variant_1x 50MP Q")
        assertEquals(1, closed)
        assertEquals("1x 50MP Q", state.selectedLensId)
        tap("lens_filter_DgAll")
        assertEquals(2, closed)
        assertEquals("1x DCG", state.selectedLensId)
        tap("lens_filter_plain")
        assertEquals(3, closed)
        assertEquals("1x Normal", state.selectedLensId)
        tap("lens_filter_FullResAll")
        assertEquals(4, closed)
    }

    private fun film() = com.rawr.camera.settings.architecture.PersistentSettingsController().state.value.values

    @Test fun theFilmsEffectsOpenTheirChoicesInTheirRow() {
        DockLayout.useForTests(0)
        var values by mutableStateOf(film())
        compose.setContent {
            CaptureTheme {
                Box(Modifier.fillMaxSize().padding(top = 300.dp)) {
                    FilmPanel(quickOf(values), {}, {},
                        { edit -> values = values.copy(filmSimLook = edit(values.filmSimLook)) }, {}, { _, _ -> }, { _, _ -> }, { _, _ -> },
                        onImportPhoto = null, onLooks = {}, modifier = Modifier.fillMaxWidth())
                }
            }
        }
        compose.onNodeWithTag("film_effect_Grain").performClick()
        compose.waitForIdle()
        compose.onNodeWithTag("film_card:grain:Strong").performTouchInput { down(center); up() }
        compose.waitForIdle()
        assertTrue(values.filmSimLook.grainEnabled)
        assertEquals(2f, values.filmSimLook.grainAmount)
        compose.onNodeWithTag("film_effect_back").performClick()
        compose.waitForIdle()
        // The spectral model beside the paper: its name on the key, the five of them in the row, the look's other values kept.
        assertEquals("HANATOS 26", filmEffectValue(FilmSheetTab.Model, quickOf(values)))
        assertEquals(5, cardsFor(FilmSheetTab.Model, quickOf(values)).size)
        compose.onNodeWithTag("film_effect_Model").performClick()
        compose.waitForIdle()
        compose.onNodeWithTag("film_card:model3").performTouchInput { down(center); up() }
        compose.waitForIdle()
        assertEquals(3, values.filmSimLook.rgbToRawMethod)
        assertEquals(2f, values.filmSimLook.grainAmount)
        assertEquals("ARCTIC 26", filmEffectValue(FilmSheetTab.Model, quickOf(values)))
        compose.onNodeWithTag("film_effect_back").performClick()
        compose.waitForIdle()
        compose.onNodeWithTag("film_effect_Halation").assertIsDisplayed()
        compose.onNodeWithTag("film_sheet_all_params").performClick()
        compose.waitForIdle()
        compose.onNodeWithTag("params_back").assertIsDisplayed()
        compose.onNodeWithTag("params_section_film").assertIsDisplayed()
        compose.onNodeWithTag("params_back").performClick()
        compose.waitForIdle()
        compose.onNodeWithTag("film_effect_Grain").assertIsDisplayed()
    }

    /** A slide film is scanned: the print's values are dimmed; the dot is on the kind the film in use is of. */
    @Test fun aSlideFilmDimsThePrintAndKeepsItsDot() {
        DockLayout.useForTests(0)
        val slide = com.rawr.camera.settings.model.FilmStocks.positiveFilmIndices.first()
        val base = film()
        val quick = quickOf(base.copy(filmSimLook = base.filmSimLook.copy(film = slide, process = 1)))
        val nav = ParamsNav().apply { open("print", "exposure") }
        fun dims(q: com.rawr.camera.model.FilmSimQuickState) =
            paramItems(q, nav, merged = false, ParamEdits({ _, _ -> })).filterIsInstance<TuneItem>().map { it.dim }
        assertTrue(dims(quick).let { it.isNotEmpty() && it.all { d -> d } })
        assertTrue(dims(quickOf(base.copy(filmSimLook = base.filmSimLook.copy(film = 0, process = 0)))).none { it })
        compose.setContent {
            CaptureTheme {
                FilmPanel(quick, {}, {}, {}, {}, { _, _ -> }, { _, _ -> }, { _, _ -> }, onImportPhoto = null, onLooks = {}, modifier = Modifier.fillMaxWidth())
            }
        }
        compose.onNodeWithTag("film_sheet_tab:Negative").performClick()
        compose.waitForIdle()
        compose.onNodeWithTag("film_sheet_tab:Slide_dot", useUnmergedTree = true).assertIsDisplayed()
        compose.onNodeWithTag("film_sheet_tab:Negative_dot", useUnmergedTree = true).assertDoesNotExist()
    }

    @Test fun aPanelToPickFromClosesEightSecondsAfterTheLastTouch() {
        var closed = 0
        compose.mainClock.autoAdvance = false
        compose.setContent {
            val touches = androidx.compose.runtime.remember { PanelTouches() }
            ClosesByItself(touches) { closed++ }
            Box(Modifier.width(100.dp).testTag("picks").countsTouches(touches).padding(20.dp))
        }
        compose.mainClock.advanceTimeBy(6_000)
        compose.onNodeWithTag("picks").performTouchInput { down(center); up() }
        compose.runOnIdle { androidx.compose.runtime.snapshots.Snapshot.sendApplyNotifications() }
        compose.mainClock.advanceTimeBy(6_000)
        assertEquals(0, closed)
        compose.mainClock.advanceTimeBy(3_000)
        assertEquals(1, closed)
    }

    @Test fun aLongChoiceTakesTheFreePlaces() {
        assertEquals(1, valueSpan("ON", 4))
        assertEquals(2, valueSpan("Supra Endura", 4))
        assertEquals(1, valueSpan("Supra Endura", 0))
        assertEquals(3, valueSpan("A name of thirty characters it", 2))
    }

    private fun quickOf(values: com.rawr.camera.settings.model.SettingsValues) =
        values.toFilmSimQuickState()

    @Test fun everyValueOfAgxsCurveIsInViewAtOnce() {
        val preset = com.rawr.camera.settings.model.AgxPreset.Default
        val quick = com.rawr.camera.model.agxStripState(com.rawr.camera.model.AgxQuickState(preset.defaults, preset.defaults), 0, preset.label)
        val nav = ParamsNav()
        nav.open("curve")
        val items = paramItems(quick, nav, merged = true, ParamEdits({ _, _ -> })).filterIsInstance<TuneItem>()
        assertEquals(10, items.size)
        nav.open("primaries")
        assertEquals(14, paramItems(quick, nav, merged = true, ParamEdits({ _, _ -> })).size)
    }

    @Test fun aSwipeDownOnTheLooksValuesKeepsThePanel() {
        DockLayout.useForTests(0)
        var closed = false
        val state = CaptureUiState(com.rawr.camera.fixtures.CaptureFixtures.baseline())
        compose.setContent {
            CaptureTheme {
                Box(Modifier.fillMaxSize().padding(top = 300.dp)) {
                    LookPanel(RenderProfileQuickState(), state, {}, {}, { closed = true }, Modifier.fillMaxWidth())
                }
            }
        }
        compose.onNodeWithTag("look_value_contrast").performTouchInput { down(center); repeat(8) { moveBy(Offset(0f, 12.dp.toPx())) }; up() }
        assertTrue(!closed)
        compose.onNodeWithTag("look_panel").performTouchInput {
            down(Offset(centerX, 6.dp.toPx())); repeat(8) { moveBy(Offset(0f, 12.dp.toPx())) }; up()
        }
        assertTrue(closed)
    }
}
