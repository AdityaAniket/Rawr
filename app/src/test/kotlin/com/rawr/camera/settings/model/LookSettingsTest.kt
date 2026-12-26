package com.rawr.camera.settings.model

import com.rawr.camera.integration.CaptureRecipe
import com.rawr.camera.renderer.RendererRecipe
import kotlin.test.*

class LookSettingsTest {
    private val screen = ImportedLutProfile("screen", "Screen", emptyList())
    private val log = ImportedLutProfile("log", "Log", emptyList(), inputGamut = LutGamut.ArriWideGamut3,
        inputTransfer = LutTransfer.LogC3)

    @Test fun controlsFollowTheNativeLayout() {
        val c = LookSettings(tonemap = LookTonemap.Filmic, vibrance = 20f, filmicWhite = 5f, lookLutStrength = 0.4f)
            .toControls()
        assertEquals(275, c.size)  // tonemap/LookSpec.h look_controls::kCount
        assertEquals(2f, c[0])
        assertEquals(20f, c[2])
        assertEquals(5f, c[7])
        assertEquals(0f, c[12])  // base curve: darktable's neutral preset
        assertEquals(0.4f, c[53])  // kLookLutStrength
        // Dynamic Range (kDrTarget..kDehazeDistance): the default look is Medium, no dehaze.
        assertEquals(listOf(7f, 0f, 0f, 0f, 0f, 0.2f), c.sliceArray(54 until 60).toList())
    }

    @Test fun gradingCurvesAreTidiedAndKeptInTheLook() {
        assertTrue(GradingCurves().isNeutral)
        val messy = listOf(CurvePoint(2f, 3f), CurvePoint(-4f, -6f), CurvePoint(2.05f, 9f), CurvePoint(50f, -50f),
            CurvePoint(Float.NaN, 0f))
        // Sorted, clamped to the span, a point closer than 0.1 stops to the one before is dropped, NaN is dropped.
        // The ends are at the ends of the graph: (8, -10) is already there, a node is added on the end tangent at -10 (clamped to the span).
        assertEquals(listOf(CurvePoint(-10f, -10f), CurvePoint(-4f, -6f), CurvePoint(2f, 3f), CurvePoint(8f, -10f)), GradingCurves.tidy(messy))
        assertEquals(GradingCurves.IDENTITY, GradingCurves.tidy(listOf(CurvePoint(0f, 1f))))
        assertEquals(16, GradingCurves.tidy((0 until 40).map { CurvePoint(-9f + it * 0.4f, it * 0.1f) }).size)
        val look = LookSettings(curves = GradingCurves().with(1, listOf(CurvePoint(-10f, -10f), CurvePoint(0f, 0.5f), CurvePoint(8f, 8f))))
        assertFalse(look.curves.isNeutral)
        // The controls carry the count, then the points; a look without curves sends the identity.
        val c = look.toControls()
        val red = LookSettings.CURVES + LookSettings.CURVE_STRIDE
        assertEquals(listOf(3f, -10f, -10f, 0f, 0.5f, 8f, 8f), c.sliceArray(red until red + 7).toList())
        assertEquals(listOf(2f, -10f, -10f, 8f, 8f), c.sliceArray(LookSettings.CURVES until LookSettings.CURVES + 5).toList())
        // Saved looks and recipes bring the curves back; older ones (no curves) read as neutral.
        assertEquals(look, LookSettings.fromJson(org.json.JSONObject(look.toJson().toString())))
        assertEquals(look.curves, LookSettings.fromRecipe(c.joinToString(","), null, ColorRenderProfile.RawrBase, null).curves)
        assertTrue(LookSettings.fromRecipe(c.take(142).joinToString(","), null, ColorRenderProfile.RawrBase, null).curves.isNeutral)
        assertFalse(LookSettings().toJson().has("curves"))
    }

    @Test fun localTonePresetsAreNumbers() {
        val presets = LocalToneLevel.entries.associateWith { LookSettings(localToneShadows = 40f).withLocalTone(it) }
        assertEquals(0f, presets.getValue(LocalToneLevel.Off).toControls()[54])
        assertEquals(9f, presets.getValue(LocalToneLevel.Soft).toControls()[54])
        assertEquals(7f, presets.getValue(LocalToneLevel.Medium).toControls()[54])
        assertEquals(5f, presets.getValue(LocalToneLevel.Strong).toControls()[54])
        // A preset zeroes the sliders and reads back as itself.
        presets.forEach { (level, look) ->
            assertEquals(0f, look.toControls()[55])
            assertEquals(level, look.localToneLevel)
        }
        // Moving any number off a preset reads as Custom, and the sliders are sent as they are.
        val custom = LookSettings(localToneTarget = 4.5f, localToneShadows = 30f, localToneHighlights = -20f,
            localToneDetail = 15f, dehazeOn = true, dehaze = 0.4f, dehazeDistance = 0.5f)
        assertEquals(null, custom.localToneLevel)
        assertEquals(null, LookSettings().withLocalTone(LocalToneLevel.Strong).copy(localToneDetail = 1f).localToneLevel)
        assertEquals(listOf(4.5f, 30f, -20f, 15f, 0.4f, 0.5f), custom.toControls().sliceArray(54 until 60).toList())
        // Off keeps the sliders usable, and keeps Range for when Automatic comes back on.
        val off = LookSettings(localToneTarget = 5f, localToneAuto = false, localToneShadows = 25f)
        assertEquals(listOf(0f, 25f), off.toControls().sliceArray(54 until 56).toList())
        assertEquals(5f, off.copy(localToneAuto = true).toControls()[54])
        val strongOff = LookSettings().withLocalTone(LocalToneLevel.Strong).withLocalTone(LocalToneLevel.Off)
        assertEquals(LocalToneLevel.Off, strongOff.localToneLevel)
        assertEquals(5f, strongOff.localToneTarget)
        assertEquals(LocalToneLevel.Strong, strongOff.copy(localToneOn = true).localToneLevel)
        // Switched off, nothing is sent whatever the other numbers are.
        val sent = strongOff.copy(localToneShadows = 30f, dehazeOn = true).toControls().sliceArray(54 until 59).toList()
        assertEquals(listOf(0f, 0f, 0f, 0f, 0.2f), sent)
        assertEquals(0f, strongOff.copy(dehazeOn = false).toControls()[58])
    }

    @Test fun looksSavedWithALevelNameKeepItsNumbers() {
        val saved = LookSettings().toJson().apply {
            put("dynamicRange", "Strong"); put("dynamicRangeTarget", 4.0); put("dynamicRangeShadows", 33.0)
        }
        assertEquals(LookSettings().withLocalTone(LocalToneLevel.Strong), LookSettings.fromJson(saved))
        val custom = LookSettings().toJson().apply {
            put("dynamicRange", "Custom"); put("dynamicRangeTarget", 6.0); put("dynamicRangeShadows", 20.0)
        }
        val read = LookSettings.fromJson(custom)
        assertEquals(6f, read.localToneTarget)
        assertEquals(20f, read.localToneShadows)
        // Builds before the Automatic switch stored 0 for off.
        val zero = LookSettings.fromJson(LookSettings().toJson().apply { remove("dynamicRangeAuto"); put("dynamicRangeTarget", 0.0) })
        assertEquals(false, zero.localToneAuto)
        assertEquals(7f, zero.localToneTarget)
    }

    @Test fun olderLooksGetTheDynamicRangeDefault() {
        val old = LookSettings(chroma = 12f).toJson().apply {
            listOf("dynamicRange", "dynamicRangeTarget", "dynamicRangeShadows", "dynamicRangeHighlights",
                "dynamicRangeDetail", "dehaze", "dehazeDistance").forEach { remove(it) }
        }
        assertEquals(LookSettings(chroma = 12f), LookSettings.fromJson(old))
        // A recipe from before the later controls were appended: 54 controls.
        val controls = LookSettings(vibrance = 5f).toControls().take(54).joinToString(",")
        val restored = LookSettings.fromRecipe(controls, null, ColorRenderProfile.RawrBase, null)
        assertEquals(LocalToneLevel.Medium, restored.localToneLevel)
        assertEquals(false, restored.dehazeOn)
        assertEquals(0.2f, restored.dehazeDistance)
    }

    @Test fun dynamicRangeRecipeRoundTrip() {
        for (look in listOf(
            LookSettings().withLocalTone(LocalToneLevel.Strong).copy(dehazeOn = true, dehaze = 0.3f),
            LookSettings().withLocalTone(LocalToneLevel.Off),
            LookSettings(localToneTarget = 6f, localToneDetail = 25f,
                dehazeOn = true, dehaze = 1f, dehazeDistance = 0.8f)
        )) {
            val restored = LookSettings.fromRecipe(look.toControls().joinToString(","), null, ColorRenderProfile.RawrBase, null)
            assertEquals(look, restored)
            assertEquals(look, LookSettings.fromJson(look.toJson()))
        }
    }

    @Test fun appendedControlsFollowTheNativeLayout() {
        // Indices are contiguous after Dynamic Range and end where the grading curves start (native kGradingCurves = 142).
        assertEquals((LookSettings.DR_TARGET + 6 until LookSettings.CURVES).toList() + 274,  // 274: this fork's kDrBlacks, after the curves
            LookControl.entries.map { it.index })
        assertEquals(142, LookSettings.CURVES)
        // Defaults: darktable's, so a default look sends the values the native decode falls back to.
        val c = LookSettings().toControls()
        assertEquals(100f, c[LookControl.CbShadowsWeight.index])  // shadows fall-off 1.0 shown as %
        assertEquals(18.45f, c[LookControl.CbGreyFulcrum.index])
        assertEquals(listOf(0f, 1f, 1f), listOf(c[88], c[89], c[90]))  // scene colour limit off by default, gamut 1, clip
        assertEquals(1f, c[LookControl.EqHueSmoothing.index])
        assertEquals(100f, c[LookControl.SigmoidWhite.index])
        assertEquals(0.0152f, c[LookControl.SigmoidBlack.index])
        assertEquals(1f, c[LookControl.FilmicAutoHardness.index])
        assertEquals(5f, c[LookControl.ProfileShadows.index])
        LookControl.entries.forEach { assertEquals(it.default, c[it.index], it.name) }
    }

    @Test fun appendedControlsRoundTrip() {
        val look = LookSettings(tonemap = LookTonemap.Filmic, chroma = 10f)
            .with(LookControl.CbShadowsHue, 220f).with(LookControl.CbShadowsChroma, 12.5f)
            .with(LookControl.CbPowerLuminance, -3f).with(LookControl.LimitClip, 0f)
            .with(LookControl.EqSatBlue, -40f).with(LookControl.EqHueGreen, 15f)
            .with(LookControl.SigmoidMethod, 1f).with(LookControl.SigmoidRedRotation, 2f)
            .with(LookControl.FilmicShadows, 2f).with(LookControl.FilmicAutoHardness, 0f).with(LookControl.FilmicHardness, 6f)
            .with(LookControl.ProfileExposure, -1.5f)
        val controls = look.toControls()
        assertEquals(220f, controls[76])
        assertEquals(-40f, controls[104])
        assertEquals(2f, controls[138])
        assertEquals(look, LookSettings.fromRecipe(controls.joinToString(","), null, ColorRenderProfile.RawrBase, null))
        assertEquals(look, LookSettings.fromJson(look.toJson()))
        // Clamped to darktable's range; choices round; setting the default drops the entry.
        assertEquals(12f, LookSettings().with(LookControl.LimitGamut, 40f)[LookControl.LimitGamut])
        assertEquals(1f, LookSettings().with(LookControl.FilmicShadows, 0.7f)[LookControl.FilmicShadows])
        assertEquals(LookSettings(), look.copy(tonemap = LookTonemap.Ntrl, chroma = 0f).let { l ->
            LookControl.entries.fold(l) { acc, c -> acc.with(c, c.default) }
        })
    }

    @Test fun aPhotosBlacksAreKeptWhenItIsDevelopedAgain() {
        val shot = LookSettings(localToneShadows = 25f).with(LookControl.LocalToneBlacks, 0.9f)
        val c = shot.toControls()
        assertEquals(0.9f, c[274])
        assertEquals(shot, LookSettings.fromRecipe(c.joinToString(","), null, ColorRenderProfile.RawrBase, null))
        assertEquals(0f, shot.copy(localToneOn = false).toControls()[274])
        // A photo from before it (274 values).
        assertEquals(0f, LookSettings.fromRecipe(c.take(274).joinToString(","), null, ColorRenderProfile.RawrBase, null)[LookControl.LocalToneBlacks])
    }

    @Test fun olderLooksGetTheAppendedDefaults() {
        // A Dynamic Range era recipe (60 controls) and look JSON without the appended keys.
        val old = LookSettings(tonemap = LookTonemap.Sigmoid, sigmoidContrast = 2f, dehazeOn = true, dehaze = 0.3f)
        val recipe = old.toControls().take(60).joinToString(",")
        assertEquals(old, LookSettings.fromRecipe(recipe, null, ColorRenderProfile.RawrBase, null))
        val json = old.with(LookControl.CbHueShift, 30f).toJson().apply { remove("cbHueShift") }
        assertEquals(old, LookSettings.fromJson(json))
        // Garbage in an appended slot keeps the default.
        val bad = old.toControls().toMutableList().also { it[LookControl.SigmoidWhite.index] = Float.NaN }
        assertEquals(old, LookSettings.fromRecipe(bad.joinToString(","), null, ColorRenderProfile.RawrBase, null))
    }

    @Test fun sigmoidPresetsMatchDarktable() {
        val smooth = LookSettings(tonemap = LookTonemap.Sigmoid).withSigmoidPreset(SigmoidPreset.Smooth)
        assertEquals(-0.2f, smooth.sigmoidSkew)
        assertEquals(15f, smooth[LookControl.SigmoidBlueInset])
        assertEquals(-3f, smooth[LookControl.SigmoidBlueRotation])
        assertEquals(0f, smooth[LookControl.SigmoidHuePreservation])
        val reinhard = smooth.withSigmoidPreset(SigmoidPreset.Reinhard)
        assertEquals(1f, reinhard[LookControl.SigmoidMethod])
        assertEquals(0f, reinhard[LookControl.SigmoidBlueInset])
        // The scene-referred default preset is the default look.
        assertEquals(LookSettings(tonemap = LookTonemap.Sigmoid), reinhard.withSigmoidPreset(SigmoidPreset.SceneReferredDefault))
    }

    @Test fun migrationMapsTodaysRendering() {
        val v = SettingsCatalog.initialState().values.copy(userLutProfiles = listOf(screen, log))
        assertEquals(LookSettings(), LookSettings.migrate(v))
        assertEquals(LookTonemap.Ntrl, LookSettings.migrate(v.copy(colorRenderProfile = ColorRenderProfile.SRgb)).tonemap)
        assertEquals(LookTonemap.AgX, LookSettings.migrate(v.copy(colorRenderProfile = ColorRenderProfile.AgX)).tonemap)
        val screenLook = LookSettings.migrate(v.copy(colorRenderProfile = ColorRenderProfile.UserLut, selectedUserLutProfileId = "screen"))
        assertEquals(LookTonemap.Ntrl, screenLook.tonemap)
        assertEquals("screen", screenLook.lookLutId)
        val logLook = LookSettings.migrate(v.copy(colorRenderProfile = ColorRenderProfile.UserLut, selectedUserLutProfileId = "log"))
        assertEquals(LookTonemap.TechnicalLut, logLook.tonemap)
        assertEquals("log", logLook.technicalLutId)
    }

    @Test fun lookEnginePicksTheRenderProfile() {
        val v = SettingsCatalog.initialState().values.copy(userLutProfiles = listOf(screen, log),
            colorRenderProfile = ColorRenderProfile.SRgb, lookEngineEnabled = true,
            look = LookSettings(tonemap = LookTonemap.TechnicalLut, technicalLutId = "log"))
        assertEquals(ColorRenderProfile.UserLut, v.regularRenderProfile())
        assertEquals("log", v.regularLutProfileId())
        val resolved = v.lookResolved()
        assertEquals(ColorRenderProfile.UserLut, resolved.colorRenderProfile)
        assertEquals("log", resolved.selectedUserLutProfileId)
        assertEquals(ColorRenderProfile.SRgb, v.copy(lookEngineEnabled = false).regularRenderProfile())
    }

    @Test fun recipeRoundTrip() {
        val library = SettingsCatalog.initialState().values.copy(userLutProfiles = listOf(screen, log))
        val look = LookSettings(tonemap = LookTonemap.Sigmoid, sigmoidContrast = 2.25f, chroma = -10f,
            lookLutId = "screen", lookLutStrength = 0.5f)
        val v = library.copy(lookEngineEnabled = true, look = look).lookResolved()
        val restored = RendererRecipe.decode(CaptureRecipe.encode(v), library)
        assertTrue(restored.lookEngineEnabled)
        assertEquals(look, restored.look)
        assertEquals(look, LookSettings.fromJson(look.toJson()))
    }
}
