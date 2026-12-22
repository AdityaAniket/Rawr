package com.rawr.camera.renderer

import com.rawr.camera.lofic.LoficToneSettings
import com.rawr.camera.settings.model.*
import org.json.JSONObject
import kotlin.test.*

class LoficToneRecipeTest {
    private val lens = "1x LOFIC"
    private val range = LoficAgxRange(8.3f, -10.8f)
    private val defaults = SettingsCatalog.initialState().values
    private val local = defaults.copy(
        photoToneMapping = PhotoToneMapping.Local, autoKeyExposure = AutoKeyExposure.Strong,
        localToneShadowsEv = 4.5f, localToneTuning = LocalToneTuning(3.2f, 4.2f, 8, true, 0.35f)
    )

    @Test fun cameraAndStandaloneUseLoficLookAcrossLensChangesAndDelayedExports() {
        val normal = defaults.copy(lastLensId = "1x", colorRenderProfile = ColorRenderProfile.SRgb,
            videoAgxPreset = AgxPreset.Sigmoid, srgbTone = ProfileTone(contrast = 12f))
        val first = normal.withLensSelected(lens)
        assertTrue(first.activeLensHasOwnLook)
        assertEquals(ColorRenderProfile.AgX, first.colorRenderProfile)
        assertEquals(AgxPreset.BlenderBase, first.agxPreset)
        assertEquals(AgxPreset.Sigmoid, first.videoAgxPreset)
        val saved = LoficToneSettings(first)
        val changed = first.withAgxLook(AgxPreset.BlenderPunchy, null)
        val back = changed.withLensSelected("1x")
        assertEquals(normal.currentLook, back.currentLook)
        assertEquals(changed.currentLook, back.withLensSelected(lens).currentLook)
        assertEquals(changed.currentLook, LoficToneSettings(back.copy(captureModeId = "video")).photo.currentLook)
        assertEquals(first.currentLook, saved.applyTo(back).currentLook)
        val shared = first.withOwnLookForActiveLens(false).withLensSelected("1x").withLensSelected(lens)
        assertFalse(shared.activeLensHasOwnLook)
        assertEquals(normal.currentLook, shared.currentLook)
    }

    @Test fun dngNoiseProfileReproducesLampRangesAndIgnoresMissingOrInvalidTags() {
        fun info(ev: Double, s: Double, o: Double) = FloatDngInfo(true, ev, true, s, o)
        val first = info(4.658327, 5.978573258253021e-7, 2.743561302117278e-12)
        assertEquals(range, first.agxRange())
        assertEquals(LoficAgxRange(8.5f, -10.4f), info(4.877827, 6.4229946878399e-7, 3.160429606590339e-12).agxRange())
        assertEquals(LoficAgxRange(6.7f, -12.5f), info(3.087712, 5.812704181392414e-7, 2.0594531590558444e-12).agxRange())
        assertNull(first.copy(lofic = false).agxRange())
        assertNull(first.copy(noiseSlope = Double.NaN).agxRange())
        assertNull(first.copy(noiseOffset = null).agxRange())
        assertNull(first.copy(baselineExposure = null).agxRange())
    }

    @Test fun dimLoficRangeUsesFullBaselineBeforeClampingEachAgxEndpoint() {
        val matrix = FloatDngInfo(true, 9.630981, true, 5.5939273737e-7, 1.5110057144e-12)
        val longer = FloatDngInfo(true, 7.454944, true, 2.169645749e-6, 5.9367080533e-12)
        assertEquals(LoficAgxRange(12f, -6.2f), matrix.agxRange())
        assertEquals(LoficAgxRange(11.1f, -7f), longer.agxRange())
        assertNull(matrix.copy(lofic = false).agxRange())
    }

    @Test fun builtInsFollowDngInBothOriginalAndEditorAndNeverChangeGlobalControls() {
        val camera = defaults.withLensSelected(lens)
        for (preset in AgxPreset.entries) {
            val v = camera.withAgxLook(preset, null)
            val original = RendererRecipe.loficOriginal(v, range)
            val draft = RendererRecipe.startingDraft(original, defaults, false, lofic = true)
            assertEquals(original, draft)
            val decoded = RendererRecipe.decode(draft, defaults)
            assertEquals(preset, decoded.agxPreset)
            assertEquals(range.apply(preset, preset.defaults), decoded.activeAgxValues())
            for (other in AgxPreset.entries) {
                val selected = decoded.withAgxLook(other, null)
                val edited = RendererRecipe.rebuiltDraft(selected, draft, original)
                assertEquals(range.apply(other, other.defaults), RendererRecipe.decode(edited, defaults).activeAgxValues())
            }
            assertEquals(preset.defaults, v.activeAgxValues())
        }
    }

    @Test fun manualLimitsAndSavedLooksSurviveAndDirectProfilesDoNotUseAgx() {
        val p = AgxPreset.BlenderBase
        val camera = defaults.withLensSelected(lens)
        val controls = p.defaults.with(AgxParameter.WhiteEv, 9f).with(AgxParameter.LookSaturation, 1.23f)
        val v = camera.copy(agxValues = mapOf(p to controls))
        fun rendered(settings: SettingsValues) = RendererRecipe.decode(RendererRecipe.loficOriginal(settings, range), settings)
        assertEquals(controls.with(AgxParameter.BlackEv, range.black), rendered(v).activeAgxValues())
        val look = AgxLook("saved", "Saved", p, controls)
        assertEquals(controls, rendered(v.copy(agxLooks = listOf(look), selectedAgxLookId = look.id)).activeAgxValues())
        for (profile in listOf(ColorRenderProfile.RawrBase, ColorRenderProfile.SRgb)) {
            val direct = v.copy(colorRenderProfile = profile, photoHighlightCompression = 235f)
            val recipe = JSONObject(RendererRecipe.loficOriginal(direct, range))
            assertEquals(profile.name, recipe.getString("colorRenderProfile"))
            assertFalse(recipe.has("agx"))
            assertEquals(235, recipe.getInt("highlightCompression"))
        }
    }

    @Test fun globalAndOffHaveNoFusionOrFictitiousCaptureKey() {
        for (strength in AutoKeyExposure.entries) {
            val photo = local.copy(photoToneMapping = PhotoToneMapping.Adaptive, autoKeyExposure = strength)
            val original = RendererRecipe.loficOriginal(photo)
            val draft = RendererRecipe.startingDraft(original, local, captured = false, lofic = true)
            val edited = RendererRecipe.rebuiltDraft(RendererRecipe.decode(draft, local), draft, original)
            for (recipe in listOf(original, draft, edited)) {
                val json = JSONObject(recipe)
                assertEquals(strength.name, json.getString("adaptiveToneMode"))
                assertFalse(json.has("capturedAutoKeyExposure"))
                assertFalse(json.has("adaptiveTone"))
                assertFalse(json.has("meterSceneKey"))
                assertEquals(0f, RendererRecipe.localToneShadows(recipe))
            }
        }
    }

    @Test fun localKeepsFullPhotoTuningAndCanSwitchBackToGlobal() {
        val original = RendererRecipe.loficOriginal(local)
        val draft = RendererRecipe.startingDraft(original, defaults, captured = false, lofic = true)
        val edited = RendererRecipe.rebuiltDraft(RendererRecipe.decode(draft, defaults), draft, original)
        for (recipe in listOf(original, draft, edited)) {
            val json = JSONObject(recipe)
            assertFalse(json.has("adaptiveToneMode"))
            assertFalse(json.has("capturedAutoKeyExposure"))
            assertEquals(2, json.getJSONObject("localTone").getInt("version"))
            assertEquals(local.localToneShadowsEv, RendererRecipe.localToneShadows(recipe))
            assertEquals(local.localToneTuning, RendererRecipe.decode(recipe, defaults).localToneTuning)
        }
        val global = RendererRecipe.withAdaptiveToneMode(RendererRecipe.withLocalTone(edited, 0f), AutoKeyExposure.Strong)
        assertEquals(0f, RendererRecipe.localToneShadows(global))
        assertEquals(AutoKeyExposure.Strong, RendererRecipe.adaptiveToneMode(global))
        assertFalse(JSONObject(global).has("capturedAutoKeyExposure"))
    }

    @Test fun queuedShotsKeepTheirOwnToneWithoutFreezingOtherPreferences() {
        val off = defaults.copy(photoToneMapping = PhotoToneMapping.Adaptive, autoKeyExposure = AutoKeyExposure.Off)
        val strong = off.copy(autoKeyExposure = AutoKeyExposure.Strong)
        val shots = listOf(local, off, strong).map(::LoficToneSettings)
        val later = defaults.copy(photoFccSteps = 4)
        val restored = shots.map { it.applyTo(later) }
        assertEquals(listOf(DynamicRangeMethod.Local, DynamicRangeMethod.Off, DynamicRangeMethod.Global),
            restored.map { it.photoDynamicRange() })
        assertEquals(local.localToneTuning, restored.first().localToneTuning)
        assertEquals(AutoKeyExposure.Strong, restored.last().autoKeyExposure)
        assertTrue(restored.all { it.photoFccSteps == later.photoFccSteps })
    }
}
