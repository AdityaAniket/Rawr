package com.rawr.camera.ui

import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.junit4.createComposeRule
import androidx.compose.ui.test.onNodeWithTag
import com.rawr.camera.fixtures.CaptureFixtures
import com.rawr.camera.fixtures.InMemoryCaptureScreenController
import com.rawr.camera.model.LensCapability
import com.rawr.camera.model.LensFilter
import com.rawr.camera.registerComposeTestActivity
import org.junit.After
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import kotlin.test.assertEquals
import kotlin.test.assertTrue

/** Rawr 17U fork: the whole capture screen in each of its five styles, with what opens over it (and the phone's tour, UiTour). */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], qualifiers = "w408dp-h880dp")
class CaptureScreensTest {
    init { registerComposeTestActivity() }

    @get:Rule val compose = createComposeRule()

    private val context: android.content.Context get() = androidx.test.core.app.ApplicationProvider.getApplicationContext()
    private val controller = InMemoryCaptureScreenController(
        CaptureFixtures.baseline().copy(lenses = listOf("0.6x Normal" to "uw", "0.6x DSG" to "uw", "1x Normal" to "main", "1x DCG" to "main",
            "1x 50MP" to "main", "Tele Normal" to "tele", "Tele DCG" to "tele").map { (id, group) -> LensCapability(id, id, group, "", group) }),
        initialSelectedLensId = "1x Normal"
    )

    @After fun tidy() {
        controller.close()
        ValuesBelowPicture.forTests = null
        DockLayout.rowActive = false
        PanelPlace.below = false
        LensFilterStore.clear(context)
        LookSheetState.open = false
        DockLayout.sheet.value = false
        DockLayout.sheetTune.value = false
        DockLayout.sheetLens.value = false
        DockLayout.fnOpen = false
        DockLayout.useForTests(0)
    }

    private fun step(name: String): String {
        val answer = compose.runOnIdle { UiTour.apply(context, controller.state.value, controller::dispatch, name) }
        assertTrue(answer.startsWith("ok"), "$name: $answer")
        compose.mainClock.advanceTimeBy(1_000)
        compose.waitForIdle()
        return answer
    }

    /** DG ALL on the 1x, its Video on 1x Normal: there and back the filter stays; another lens that is not in it takes it off. */
    @Test
    fun theLensFilterStaysOverAChangeBetweenPhotoAndVideo() {
        fun lens(id: String) = com.rawr.camera.model.LensCapability(id, id, "1", "", "wide")
        DockLayout.useForTests(0)
        LensFilterStore.set(context, mapOf("wide" to LensFilter.DgAll))
        LensFilterStore.used(context, lens("1x DCG"))
        LensFilter.broughtBack = "1x Normal"
        LensFilterStore.used(context, lens("1x Normal"))
        assertEquals(LensFilter.DgAll, LensFilterStore.filters["wide"])
        LensFilter.broughtBack = "1x DCG"
        LensFilterStore.used(context, lens("1x DCG"))
        assertEquals(LensFilter.DgAll, LensFilterStore.filters["wide"])
        LensFilterStore.used(context, lens("1x 50MP"))
        assertEquals(null, LensFilterStore.filters["wide"])
    }

    private fun show(style: Int) {
        LensFilterStore.clear(context)
        DockLayout.useForTests(style)
        ValuesBelowPicture.forTests = true  // as on the phone
        compose.setContent {
            val state by controller.state.collectAsState()
            CaptureTheme { CaptureScreen(state, controller::dispatch) }
        }
        compose.onNodeWithTag(CaptureTestTags.VIEWFINDER).assertIsDisplayed()
    }

    private fun dockOpensItsPanels(style: Int) {
        show(style)
        step("look")
        compose.onNodeWithTag("look_panel").assertIsDisplayed()
        step("options")
        compose.onNodeWithTag("quick_sheet").assertIsDisplayed()
        compose.onNodeWithTag("look_panel").assertDoesNotExist()
        step("filter")
        compose.onNodeWithTag("lens_filter").assertIsDisplayed()
        step("fn")
        compose.onNodeWithTag("lens_filter").assertDoesNotExist()
        assertTrue(step("dgall").endsWith("lenses=7 shown=4"))  // each lens's dual gain, and the one in use
    }

    @Test fun studioOpensItsPanels() = dockOpensItsPanels(0)
    @Test fun minimalOpensItsPanels() = dockOpensItsPanels(1)

    @Test fun astrosInfinityGoesBackToAutofocusAfterARestart() {
        // The app was closed on ASTRO: it opens in Photo, the 1x's focus still at infinity.
        com.rawr.camera.night.NightSettings.init(context)
        com.rawr.camera.night.NightSettings.setMode(false)
        com.rawr.camera.night.NightSettings.focusHeldOn = setOf("main")
        controller.dispatch(com.rawr.camera.architecture.SetFocusMode(com.rawr.camera.model.FocusMode.Mf))
        show(0)
        compose.waitForIdle()
        assertEquals(com.rawr.camera.model.FocusMode.Af, controller.state.value.focus.mode)
        assertEquals(emptySet(), com.rawr.camera.night.NightSettings.focusHeldOn)
    }

    @Test fun infinityOnAnotherLensWaitsForIt() {
        com.rawr.camera.night.NightSettings.init(context)
        com.rawr.camera.night.NightSettings.focusHeldOn = setOf("tele")
        controller.dispatch(com.rawr.camera.architecture.SetFocusMode(com.rawr.camera.model.FocusMode.Mf))
        show(0)
        compose.waitForIdle()
        assertEquals(setOf("tele"), com.rawr.camera.night.NightSettings.focusHeldOn)
        assertEquals(com.rawr.camera.model.FocusMode.Mf, controller.state.value.focus.mode)  // the user's own, on the 1x
        com.rawr.camera.night.NightSettings.focusHeldOn = emptySet()
    }

    @Test fun astroGoesToTheOneTimesOnDcg() {
        com.rawr.camera.night.NightSettings.init(context)
        com.rawr.camera.night.NightSettings.focusHeldOn = emptySet()
        fun pick(id: String) { compose.runOnIdle { controller.dispatch(com.rawr.camera.architecture.SelectLens(id)) }; compose.waitForIdle() }
        fun plan(p: com.rawr.camera.night.NightPlan) { compose.runOnIdle { com.rawr.camera.night.NightSettings.setPlan(p) }; compose.waitForIdle() }
        fun night(on: Boolean) { compose.runOnIdle { com.rawr.camera.night.NightSettings.setMode(on) }; compose.waitForIdle() }
        fun lens() = controller.state.value.selectedLensId
        fun focus() = controller.state.value.focus.mode
        try {
            show(0)
            plan(com.rawr.camera.night.NightPlan.StarTrails)
            pick("Tele Normal")
            night(true)
            assertEquals("Tele Normal", lens())  // STAR TRAILS: the lens in use
            assertEquals(com.rawr.camera.model.FocusMode.Mf, focus())
            plan(com.rawr.camera.night.NightPlan.Astro)
            assertEquals("1x DCG", lens())
            assertEquals(setOf("tele", "main"), com.rawr.camera.night.NightSettings.focusHeldOn)
            pick("1x Normal")
            assertEquals("1x Normal", lens())  // picked on ASTRO: it stays
            night(false)
            assertEquals(com.rawr.camera.model.FocusMode.Af, focus())
            assertEquals(setOf("tele"), com.rawr.camera.night.NightSettings.focusHeldOn)
            pick("Tele Normal")
            assertEquals(emptySet(), com.rawr.camera.night.NightSettings.focusHeldOn)
            night(true)
            assertEquals("1x DCG", lens())  // each time ASTRO comes on
        } finally {
            com.rawr.camera.night.NightSettings.setMode(false)
            com.rawr.camera.night.NightSettings.setPlan(com.rawr.camera.night.NightPlan.Auto)
            com.rawr.camera.night.NightSettings.focusHeldOn = emptySet()
        }
    }

    @Test fun theLensAstroGoesTo() {
        fun of(vararg ids: String) = astroLens(ids.map { LensCapability(it, it) })
        assertEquals("1x DCG", of("0.6x Normal", "1x Normal", "1x DCG", "Tele DCG"))
        assertEquals("1x Normal", of("0.6x Normal", "1x 50MP", "1x Normal", "1x ISZ"))
        assertEquals("1x", of("0.6x", "1x", "3x"))
        assertEquals(null, of("L14", "L35"))
    }

    @Test fun whatAstroDoesWithTheFocus() {
        fun step(stars: Boolean, move: Boolean = false, mf: Boolean = true, set: Boolean = false, held: Boolean = false) =
            nightFocusStep(stars, move, mf, set, held)
        assertEquals(NightFocusStep.ToAstroLens, step(stars = true, move = true))
        assertEquals(NightFocusStep.Infinity, step(stars = true))
        assertEquals(NightFocusStep.None, step(stars = true, set = true, held = true))  // a focus set by hand on ASTRO stays
        assertEquals(NightFocusStep.BackToAf, step(stars = false, held = true))
        assertEquals(NightFocusStep.None, step(stars = false))  // a manual focus of the user's own is not touched
    }

    @Test fun classicKeepsItsOwnSheetsAndEveryLens() {
        show(2)
        step("look")
        compose.onNodeWithTag(CaptureTestTags.TONEMAP_STRIP).assertIsDisplayed()
        compose.onNodeWithTag("look_panel").assertDoesNotExist()
        step("options")
        compose.onNodeWithTag("quick_sheet").assertIsDisplayed()
        assertTrue(step("dgall").endsWith("lenses=7 shown=7"))
        listOf("0.6x Normal", "1x Normal", "Tele Normal").forEach { compose.onNodeWithTag(CaptureTestTags.lens(it)).assertExists() }
    }

    @Test fun originalShowsEveryLens() {
        show(3)
        assertTrue(step("dgall").endsWith("lenses=7 shown=7"))
    }

    @Test fun aFilterSetInStudioWaitsThereWhileOnClassic() {
        show(0)
        step("dgall")
        assertTrue(step("style2").contains("screen=Classic"))
        assertEquals(emptyMap(), LensFilterStore.filters)
        assertEquals("0.6x Normal", LensFilterStore.shown(context, "uw", controller.state.value.capabilities.lenses.filter { it.group == "uw" }, "1x Normal").id)
        step("style0")
        assertEquals(LensFilter.DgAll, LensFilterStore.filters["uw"])
    }

    @Test fun theTourPutsEverythingBack() {
        show(1)
        LensFilterStore.set(context, mapOf("tele" to LensFilter.Dg))
        step("start")
        (0..3).forEach { step("style$it"); step("look") }
        step("dgall")
        step("end")
        assertEquals(1, DockLayout.style)
        assertEquals(mapOf("tele" to LensFilter.Dg), LensFilterStore.saved)
        assertEquals(false, LookSheetState.open)
    }
}
