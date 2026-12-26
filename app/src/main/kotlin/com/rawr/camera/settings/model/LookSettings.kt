package com.rawr.camera.settings.model

import org.json.JSONArray
import org.json.JSONObject

/**
 * The look engine's tonemap (Settings > Experimental > Rextone Engine). RAWR NTRL, AgX and a Technical LUT
 * render through their existing native profiles; Sigmoid, filmic rgb, Custom curve and Profile curve run
 * in the shader after the look table ([shaderKind], native tonemap::look::Tonemapper).
 */
enum class LookTonemap(val label: String, val shaderKind: Int) {
    Ntrl("RAWR NTRL", 0),
    AgX("AgX", 0),
    Sigmoid("Sigmoid", 1),
    Filmic("filmic rgb", 2),
    CustomCurve("Custom curve", 3),
    ProfileCurve("Profile curve", 4),
    TechnicalLut("Technical LUT", 0);

    val renderProfile: ColorRenderProfile
        get() = when (this) {
            AgX -> ColorRenderProfile.AgX
            TechnicalLut -> ColorRenderProfile.UserLut
            else -> ColorRenderProfile.RawrBase
        }
}

/**
 * The look's Local tone presets: Off is the explicit master switch ([LookSettings.localToneOn] false: the
 * stage does not run, whatever the other numbers are); Soft / Medium / Strong switch it on with automatic compression
 * and a regional-range target in stops (Durand & Dorsey), and zero the Shadows / Highlights / Local contrast sliders.
 * A look stores those numbers, not the preset, and reads as Custom ([LookSettings.localToneLevel] null) once they
 * match none.
 * Native: look_controls::kDrTarget (0 = automatic compression off).
 */
enum class LocalToneLevel(val label: String, val target: Float) {
    Off("Off", 0f),
    Soft("Soft", 9f),
    Medium("Medium", 7f),
    Strong("Strong", 5f)
}

/**
 * The look controls from native look_controls::kCbHueShift onwards: every plain slider and
 * choice the engine implements, in darktable's UI units with its $MIN..$MAX and $DEFAULT. Switches and choices are
 * 0 / 1 / enum values ([choices]). Sources: darktable src/iop/colorbalancergb.c, channelmixerrgb.c (gamut handling),
 * colorequal.c (slider view: saturation / brightness as (gain - 1) x 100 %), sigmoid.c, filmicrgb.c; the Profile curve
 * values are the DNG SDK's dng_render exposure / shadows (ranges ours, the SDK has none).
 */
enum class LookControl(val index: Int, val default: Float, val min: Float, val max: Float, val choices: List<String>? = null) {
    // colour balance rgb: master
    CbHueShift(60, 0f, -180f, 180f),
    CbContrast(61, 0f, -100f, 100f),
    CbChromaShadows(62, 0f, -100f, 100f), CbChromaMidtones(63, 0f, -100f, 100f), CbChromaHighlights(64, 0f, -100f, 100f),
    CbSaturationShadows(65, 0f, -100f, 100f), CbSaturationMidtones(66, 0f, -100f, 100f),
    CbSaturationHighlights(67, 0f, -100f, 100f),
    CbBrillianceShadows(68, 0f, -100f, 100f), CbBrillianceMidtones(69, 0f, -100f, 100f),
    CbBrillianceHighlights(70, 0f, -100f, 100f),
    // colour balance rgb: 4 ways (luminance %, chroma %, hue degrees)
    CbGlobalLuminance(71, 0f, -100f, 100f), CbGlobalChroma(72, 0f, 0f, 100f), CbGlobalHue(73, 0f, 0f, 360f),
    CbShadowsLuminance(74, 0f, -100f, 100f), CbShadowsChroma(75, 0f, 0f, 100f), CbShadowsHue(76, 0f, 0f, 360f),
    CbHighlightsLuminance(77, 0f, -100f, 100f), CbHighlightsChroma(78, 0f, 0f, 100f), CbHighlightsHue(79, 0f, 0f, 360f),
    CbPowerLuminance(80, 0f, -100f, 100f), CbPowerChroma(81, 0f, 0f, 100f), CbPowerHue(82, 0f, 0f, 360f),
    // colour balance rgb: masks
    CbShadowsWeight(83, 100f, 0f, 300f),
    CbHighlightsWeight(84, 100f, 0f, 300f),
    CbMaskGreyFulcrum(85, 18.45f, 0f, 100f),
    CbWhiteFulcrum(86, 0f, -16f, 16f),
    CbGreyFulcrum(87, 18.45f, 0.01f, 100f),
    // scene colour limit (colour calibration gamut handling)
    LimitOn(88, 0f, 0f, 1f, listOf("Off", "On")),
    LimitGamut(89, 1f, 0f, 12f),
    LimitClip(90, 1f, 0f, 1f, listOf("Off", "On")),
    // colour equalizer: hue (degrees), saturation (%), brightness (%) per node, then the options
    EqHueRed(91, 0f, -180f, 180f), EqHueOrange(92, 0f, -180f, 180f), EqHueYellow(93, 0f, -180f, 180f),
    EqHueGreen(94, 0f, -180f, 180f), EqHueCyan(95, 0f, -180f, 180f), EqHueBlue(96, 0f, -180f, 180f),
    EqHueLavender(97, 0f, -180f, 180f), EqHueMagenta(98, 0f, -180f, 180f),
    EqSatRed(99, 0f, -100f, 100f), EqSatOrange(100, 0f, -100f, 100f), EqSatYellow(101, 0f, -100f, 100f),
    EqSatGreen(102, 0f, -100f, 100f), EqSatCyan(103, 0f, -100f, 100f), EqSatBlue(104, 0f, -100f, 100f),
    EqSatLavender(105, 0f, -100f, 100f), EqSatMagenta(106, 0f, -100f, 100f),
    EqBrightRed(107, 0f, -100f, 100f), EqBrightOrange(108, 0f, -100f, 100f), EqBrightYellow(109, 0f, -100f, 100f),
    EqBrightGreen(110, 0f, -100f, 100f), EqBrightCyan(111, 0f, -100f, 100f), EqBrightBlue(112, 0f, -100f, 100f),
    EqBrightLavender(113, 0f, -100f, 100f), EqBrightMagenta(114, 0f, -100f, 100f),
    EqNodePlacement(115, 0f, -23f, 23f),
    EqHueSmoothing(116, 1f, 0.05f, 2f),
    EqWhiteLevel(117, 1f, -2f, 16f),
    // sigmoid
    SigmoidWhite(118, 100f, 20f, 1600f),
    SigmoidBlack(119, 0.0152f, 0f, 15f),
    SigmoidMethod(120, 0f, 0f, 1f, listOf("per channel", "RGB ratio")),
    SigmoidHuePreservation(121, 100f, 0f, 100f),
    SigmoidRedInset(122, 0f, 0f, 99f), SigmoidGreenInset(123, 0f, 0f, 99f), SigmoidBlueInset(124, 0f, 0f, 99f),
    // rotation: darktable -0.4..0.4 rad, shown in degrees
    SigmoidRedRotation(125, 0f, -22.918312f, 22.918312f), SigmoidGreenRotation(126, 0f, -22.918312f, 22.918312f),
    SigmoidBlueRotation(127, 0f, -22.918312f, 22.918312f),
    SigmoidPurity(128, 0f, 0f, 100f),
    // filmic rgb
    FilmicGreySource(129, 18.45f, 0f, 100f),
    FilmicGreyTarget(130, 18.45f, 1f, 50f),
    FilmicBlackTarget(131, 0.01517634f, 0f, 20f),
    FilmicWhiteTarget(132, 100f, 0f, 1600f),
    FilmicHardness(133, 4f, 1f, 10f),
    FilmicSaturation(134, 0f, -200f, 200f),
    FilmicBalance(135, 0f, -50f, 50f),
    FilmicAutoHardness(136, 1f, 0f, 1f, listOf("Off", "On")),
    FilmicCustomGrey(137, 0f, 0f, 1f, listOf("Off", "On")),
    // contrast in shadows / highlights: dt_iop_filmicrgb_curve_type_t POLY_4, POLY_3, RATIONAL
    FilmicShadows(138, 0f, 0f, 2f, listOf("hard", "soft", "safe")),
    FilmicHighlights(139, 0f, 0f, 2f, listOf("hard", "soft", "safe")),
    // Profile curve (DNG SDK)
    ProfileExposure(140, 0f, -4f, 4f),
    ProfileShadows(141, 5f, 0f, 100f),
    /** Rawr 17U fork: EV Local tone takes off the darkest tones. No slider: RAWR 17U LUMA sets it on a photo's own look. */
    LocalToneBlacks(274, 0f, 0f, 2f);

    /** JSON key: the name with a lower-case first letter. */
    val key: String get() = name.replaceFirstChar { it.lowercaseChar() }

    /** [v] in range; a choice rounds to a whole value. */
    fun clamp(v: Float): Float = v.coerceIn(min, max).let { if (choices != null) kotlin.math.round(it) else it }
}

/** The look builder tabs that edit a [LookSettings]. */
enum class LookTab { Spatial, Colour, Curves, Tonemap, LookLut }

/** A point of a grading curve: x and y in stops from mid-grey (scene light before the tonemap). */
data class CurvePoint(val x: Float, val y: Float)

/**
 * The grading curves L (luminance), R, G and B, applied to scene light before the tonemap (darktable rgbcurve: L is
 * the linked-channels curve with luminance preserved, R / G / B are the independent channels). Each channel keeps
 * 2 to [MAX_POINTS] points, sorted, at least [MIN_DX] stops apart, inside [SPAN_MIN]..[SPAN_MAX].
 */
data class GradingCurves(
    val l: List<CurvePoint> = IDENTITY,
    val r: List<CurvePoint> = IDENTITY,
    val g: List<CurvePoint> = IDENTITY,
    val b: List<CurvePoint> = IDENTITY
) {
    fun channel(index: Int): List<CurvePoint> = when (index) { 0 -> l; 1 -> r; 2 -> g; else -> b }

    /** Every point on the diagonal in every channel: the curves do nothing. */
    val isNeutral: Boolean get() = (0 until 4).all { c -> channel(c).all { it.x == it.y } }

    /** This set with [points] as channel [index] (0 L, 1 R, 2 G, 3 B), tidied up; fewer than 2 points = identity. */
    fun with(index: Int, points: List<CurvePoint>): GradingCurves {
        val tidy = tidy(points)
        return when (index) { 0 -> copy(l = tidy); 1 -> copy(r = tidy); 2 -> copy(g = tidy); else -> copy(b = tidy) }
    }

    companion object {
        const val MAX_POINTS = 16
        const val SPAN_MIN = -10f
        const val SPAN_MAX = 8f
        const val MIN_DX = 0.1f
        /** darktable's default curve: a node in each corner of the graph, on the diagonal. */
        val IDENTITY = listOf(CurvePoint(SPAN_MIN, SPAN_MIN), CurvePoint(SPAN_MAX, SPAN_MAX))

        fun tidy(points: List<CurvePoint>): List<CurvePoint> {
            val out = ArrayList<CurvePoint>()
            points.filter { it.x.isFinite() && it.y.isFinite() }
                .map { CurvePoint(it.x.coerceIn(SPAN_MIN, SPAN_MAX), it.y.coerceIn(SPAN_MIN, SPAN_MAX)) }
                .sortedBy { it.x }
                .forEach { p -> if (out.isEmpty() || p.x - out.last().x >= MIN_DX) out.add(p) }
            if (out.size < 2) return IDENTITY
            // The first and last nodes sit at the ends of the graph (darktable's rgb curve has a node at 0 and at 1):
            // one that stops short is moved there when it is within [MIN_DX], else a node is added on the end tangent.
            if (out.first().x > SPAN_MIN) {
                val f = out.first(); val n = out[1]
                if (f.x - SPAN_MIN < MIN_DX) out[0] = CurvePoint(SPAN_MIN, f.y)
                else out.add(0, CurvePoint(SPAN_MIN, (f.y - (n.y - f.y) / (n.x - f.x) * (f.x - SPAN_MIN)).coerceIn(SPAN_MIN, SPAN_MAX)))
            }
            if (out.last().x < SPAN_MAX) {
                val l = out.last(); val p = out[out.size - 2]
                if (SPAN_MAX - l.x < MIN_DX) out[out.lastIndex] = CurvePoint(SPAN_MAX, l.y)
                else out.add(CurvePoint(SPAN_MAX, (l.y + (l.y - p.y) / (l.x - p.x) * (SPAN_MAX - l.x)).coerceIn(SPAN_MIN, SPAN_MAX)))
            }
            while (out.size > MAX_POINTS) out.removeAt(1)
            return out
        }
    }
}

/** An AgX preset with the control values the look stores for it. */
data class AgxLookData(val preset: AgxPreset, val values: AgxValues) {
    companion object {
        val Rawr = AgxLookData(AgxPreset.Rawr, AgxPreset.Rawr.defaults)
    }
}

/**
 * One look: tonemap + its controls, the colour controls and an optional Look LUT. Units follow darktable
 * (colour balance rgb %, sigmoid, filmic rgb EV / %). Native layout: tonemap/LookSpec.h look_controls.
 */
data class LookSettings(
    val tonemap: LookTonemap = LookTonemap.Ntrl,
    val technicalLutId: String? = null,
    val chroma: Float = 0f,
    val vibrance: Float = 0f,
    val saturation: Float = 0f,
    val brilliance: Float = 0f,
    val sigmoidContrast: Float = 1.5f,
    val sigmoidSkew: Float = 0f,
    val filmicWhite: Float = 4.56f,
    val filmicBlack: Float = -7.65f,
    val filmicContrast: Float = 1f,
    val filmicLatitude: Float = 0.01f,
    /** darktable base curve "preserve colors": 0 none, 1 luminance, 2 max, 3 average, 4 sum, 5 norm, 6 power. */
    val curvePreserve: Int = 1,
    val lookLutId: String? = null,
    val lookLutStrength: Float = 1f,
    /** Master switch: off, the Local tone stage does not run (the other numbers are kept). */
    val localToneOn: Boolean = true,
    /** Automatic compression: only scenes wider than [localToneTarget] are compressed. Off: the sliders act at fixed strength. */
    val localToneAuto: Boolean = true,
    /** Range in stops the automatic compression keeps (kept while Automatic is off). Ours: Medium is the default level. */
    val localToneTarget: Float = LocalToneLevel.Medium.target,
    /** -100..100 (local Laplacian curve: bright / dark surround tails, mid-tone detail). */
    val localToneShadows: Float = 0f,
    val localToneHighlights: Float = 0f,
    val localToneDetail: Float = 0f,
    /** Master switch: off, the Dehaze stage does not run (strength and distance are kept). */
    val dehazeOn: Boolean = false,
    /** darktable haze removal (hazeremoval.c defaults): strength 0..1, distance 0..1. */
    val dehaze: Float = 0.2f,
    val dehazeDistance: Float = 0.2f,
    /**
     * The AgX preset and controls this look carries when its tonemap is AgX. Null: the look uses the app's own AgX
     * settings (a look read from an older recipe, which keeps them separately).
     */
    val agx: AgxLookData? = null,
    /** Grading curves, applied before the tonemap. */
    val curves: GradingCurves = GradingCurves(),
    /**
     * The Custom curve tonemap's nodes (darktable base curve, x and y in 0..1, 2 to [BASE_CURVE_MAX] of them, x rising).
     * Empty is darktable's "neutral" curve ([BASE_CURVE_NEUTRAL]).
     */
    val baseCurve: List<CurvePoint> = emptyList(),
    /** Local tone in video and its viewfinder; photos always use the look's own settings. */
    val localToneInVideo: Boolean = true,
    /** Dehaze in video and its viewfinder; photos always use the look's own settings. */
    val dehazeInVideo: Boolean = true,
    /**
     * Film simulation as the look's rendering (photos only): the film values and the stock they started from are kept
     * while it is switched off. With film on, the tonemap, grade and Look LUT do not run; exposure, Local tone and
     * Dehaze still run before it.
     */
    val filmOn: Boolean = false,
    val film: FilmSimLook = FilmFactoryPresets.baseLook,
    val filmPresetId: String? = null,
    /**
     * Rawr 17U fork: photos follow the light ([BuiltInLooks.Rawr17U]). In strong daylight, with Rawr AE in Matrix, the
     * exposure rises where the highlights have room, Local tone Shadows go up (less when the look already lifts them)
     * and the RAW keeps a bright sky. The camera session does it (SessionFrameCallbacks.cpp); the 17 Ultra only.
     */
    val daylight: Boolean = false,
    /** The [LookControl]s that differ from their defaults (kept normalised by [with], so equal looks compare equal). */
    val params: Map<LookControl, Float> = emptyMap()
) {
    operator fun get(c: LookControl): Float = params[c] ?: c.default

    /** This look with [c] set to [v] (clamped to darktable's range; a default value drops out of [params]). */
    fun with(c: LookControl, v: Float): LookSettings {
        if (!v.isFinite()) return this
        val clamped = c.clamp(v)
        return copy(params = if (clamped == c.default) params - c else params + (c to clamped))
    }

    /** The preset these numbers are (Off when the stage is switched off), or null (Custom). */
    val localToneLevel: LocalToneLevel?
        get() = if (!localToneOn) LocalToneLevel.Off
        else if (!localToneAuto || localToneShadows != 0f || localToneHighlights != 0f || localToneDetail != 0f) null
        else LocalToneLevel.entries.firstOrNull { it != LocalToneLevel.Off && it.target == localToneTarget }

    /** A preset: Off only switches the stage off (every number is kept); the others switch it on and set Range. */
    fun withLocalTone(level: LocalToneLevel): LookSettings =
        if (level == LocalToneLevel.Off) copy(localToneOn = false)
        else copy(localToneOn = true, localToneAuto = true, localToneTarget = level.target,
            localToneShadows = 0f, localToneHighlights = 0f, localToneDetail = 0f)

    /** The imported LUT ids this look uses (the Technical LUT only while it is the tonemap). */
    fun lutIds(): List<String> =
        listOfNotNull(technicalLutId.takeIf { tonemap == LookTonemap.TechnicalLut }, lookLutId).distinct()

    /** The LUT ids this look uses that are not in [known]. */
    fun missingLutIds(known: Collection<String>): List<String> = lutIds().filter { it !in known }

    /** look_controls::kCount values; the base curve nodes stay at darktable's "neutral" preset (count 0). */
    fun toControls(): FloatArray = FloatArray(CONTROL_COUNT).also {
        it[0] = tonemap.shaderKind.toFloat()
        it[1] = chroma; it[2] = vibrance; it[3] = saturation; it[4] = brilliance
        it[5] = sigmoidContrast; it[6] = sigmoidSkew
        it[7] = filmicWhite; it[8] = filmicBlack; it[9] = filmicContrast; it[10] = filmicLatitude
        it[11] = curvePreserve.toFloat(); it[12] = 0f
        it[LOOK_LUT_STRENGTH] = lookLutStrength
        it[DR_TARGET] = if (localToneOn && localToneAuto) localToneTarget else 0f
        it[DR_TARGET + 1] = if (localToneOn) localToneShadows else 0f
        it[DR_TARGET + 2] = if (localToneOn) localToneHighlights else 0f
        it[DR_TARGET + 3] = if (localToneOn) localToneDetail else 0f
        it[DR_TARGET + 4] = if (dehazeOn) dehaze else 0f
        it[DR_TARGET + 5] = dehazeDistance
        for (c in LookControl.entries) it[c.index] = get(c)
        if (!localToneOn) it[LookControl.LocalToneBlacks.index] = 0f
        for (ch in 0 until 4) {
            val base = CURVES + ch * CURVE_STRIDE
            val points = curves.channel(ch)
            it[base] = points.size.toFloat()
            points.forEachIndexed { k, p -> it[base + 1 + 2 * k] = p.x; it[base + 2 + 2 * k] = p.y }
        }
        it[12] = baseCurve.size.toFloat()
        baseCurve.forEachIndexed { k, p -> it[13 + 2 * k] = p.x; it[14 + 2 * k] = p.y }
    }

    /** True when [tab] holds anything other than its defaults. */
    fun isTabChanged(tab: LookTab): Boolean = this != resetTab(tab)

    /**
     * This look with the controls of [tab] back at their defaults. Film and the Look LUT choice of other tabs stay;
     * the tonemap itself stays chosen, only its controls reset.
     */
    fun resetTab(tab: LookTab): LookSettings {
        val d = LookSettings()
        fun keep(prefixes: List<String>) = params.filterKeys { c -> prefixes.none { c.name.startsWith(it) } }
        return when (tab) {
            LookTab.Spatial -> copy(localToneOn = d.localToneOn, localToneAuto = d.localToneAuto, localToneTarget = d.localToneTarget,
                localToneShadows = 0f, localToneHighlights = 0f, localToneDetail = 0f, dehazeOn = d.dehazeOn, dehaze = d.dehaze,
                dehazeDistance = d.dehazeDistance, localToneInVideo = d.localToneInVideo, dehazeInVideo = d.dehazeInVideo)
            LookTab.Colour -> copy(chroma = 0f, vibrance = 0f, saturation = 0f, brilliance = 0f,
                params = keep(listOf("Cb", "Limit", "Eq")))
            LookTab.Curves -> copy(curves = GradingCurves())
            LookTab.LookLut -> copy(lookLutId = null, lookLutStrength = d.lookLutStrength)
            LookTab.Tonemap -> copy(sigmoidContrast = d.sigmoidContrast, sigmoidSkew = d.sigmoidSkew,
                filmicWhite = d.filmicWhite, filmicBlack = d.filmicBlack, filmicContrast = d.filmicContrast,
                filmicLatitude = d.filmicLatitude, curvePreserve = d.curvePreserve, baseCurve = emptyList(),
                agx = agx?.let { AgxLookData(it.preset, it.preset.defaults) },
                params = keep(listOf("Sigmoid", "Filmic", "Profile")))
        }
    }

    /** The Custom curve nodes in effect: the stored ones, or darktable's neutral curve. */
    val baseCurvePoints: List<CurvePoint> get() = baseCurve.ifEmpty { BASE_CURVE_NEUTRAL }

    /** This look with Custom curve nodes [points] (tidied; the neutral curve or anything unusable is stored as empty). */
    /** The native colour profile: a Technical LUT with no LUT chosen yet renders as RAWR NTRL. */
    val renderProfile: ColorRenderProfile
        get() = if (tonemap == LookTonemap.TechnicalLut && technicalLutId == null) ColorRenderProfile.RawrBase else tonemap.renderProfile

    fun withBaseCurve(points: List<CurvePoint>): LookSettings = copy(baseCurve = tidyBaseCurve(points))

    fun toJson(): JSONObject = JSONObject().apply {
        put("tonemap", tonemap.name)
        put("technicalLutId", technicalLutId ?: JSONObject.NULL)
        put("chroma", chroma.toDouble()); put("vibrance", vibrance.toDouble())
        put("saturation", saturation.toDouble()); put("brilliance", brilliance.toDouble())
        put("sigmoidContrast", sigmoidContrast.toDouble()); put("sigmoidSkew", sigmoidSkew.toDouble())
        put("filmicWhite", filmicWhite.toDouble()); put("filmicBlack", filmicBlack.toDouble())
        put("filmicContrast", filmicContrast.toDouble()); put("filmicLatitude", filmicLatitude.toDouble())
        put("curvePreserve", curvePreserve)
        put("lookLutId", lookLutId ?: JSONObject.NULL)
        put("lookLutStrength", lookLutStrength.toDouble())
        put("localToneOn", localToneOn)
        put("dehazeOn", dehazeOn)
        put("dynamicRangeAuto", localToneAuto)
        put("dynamicRangeTarget", localToneTarget.toDouble())
        put("dynamicRangeShadows", localToneShadows.toDouble())
        put("dynamicRangeHighlights", localToneHighlights.toDouble())
        put("dynamicRangeDetail", localToneDetail.toDouble())
        put("dehaze", dehaze.toDouble()); put("dehazeDistance", dehazeDistance.toDouble())
        put("localToneInVideo", localToneInVideo); put("dehazeInVideo", dehazeInVideo)
        if (daylight) put("daylight", true)
        if (filmOn || film != FilmFactoryPresets.baseLook || filmPresetId != null) {
            put("filmOn", filmOn)
            put("film", com.rawr.camera.settings.preferences.FilmSimCodec.encodeLook(film))
            filmPresetId?.let { put("filmPresetId", it) }
        }
        if (!curves.isNeutral) put("curves", JSONObject().apply {
            listOf("l", "r", "g", "b").forEachIndexed { ch, key ->
                put(key, JSONArray().apply { curves.channel(ch).forEach { p -> put(JSONArray().put(p.x.toDouble()).put(p.y.toDouble())) } })
            }
        })
        if (baseCurve.isNotEmpty()) put("baseCurve", JSONArray().apply { baseCurve.forEach { p -> put(JSONArray().put(p.x.toDouble()).put(p.y.toDouble())) } })
        agx?.let { data ->
            put("agxPreset", data.preset.name)
            put("agxValues", JSONObject().apply {
                AgxCatalog.all.forEach { put(it.jsonKey, data.values.valueOf(it.parameter).toDouble()) }
            })
        }
        for ((c, v) in params) put(c.key, v.toDouble())
    }

    companion object {
        const val BASE_CURVE_MAX = 20
        /** darktable's base curve "neutral" preset. */
        val BASE_CURVE_NEUTRAL = listOf(CurvePoint(0f, 0f), CurvePoint(0.005f, 0.0025f), CurvePoint(0.15f, 0.3f),
            CurvePoint(0.4f, 0.7f), CurvePoint(0.75f, 0.95f), CurvePoint(1f, 1f))

        /** Nodes as darktable accepts them (x strictly rising, both axes 0..1, 2 to 20 nodes); otherwise, or when neutral, empty. */
        fun tidyBaseCurve(points: List<CurvePoint>): List<CurvePoint> {
            val clean = points.filter { it.x.isFinite() && it.y.isFinite() }
                .map { CurvePoint(it.x.coerceIn(0f, 1f), it.y.coerceIn(0f, 1f)) }.sortedBy { it.x }
            val out = ArrayList<CurvePoint>()
            clean.forEach { p -> if (out.isEmpty() || p.x - out.last().x >= 0.002f) out.add(p) }
            return if (out.size < 2 || out == BASE_CURVE_NEUTRAL) emptyList() else out.take(BASE_CURVE_MAX)
        }

        /** Index of the Look LUT strength: after 13 fixed controls + 20 base curve nodes (x, y). */
        const val LOOK_LUT_STRENGTH = 13 + 40
        /** Dynamic Range: target, shadows, highlights, detail, dehaze strength, dehaze distance. */
        const val DR_TARGET = LOOK_LUT_STRENGTH + 1
        /** Appended controls ([LookControl]) follow Dynamic Range; native look_controls::kCount. */
        /** Grading curves (L, R, G, B): per channel the point count, then 16 x, y pairs; native look_controls::kGradingCurves. */
        const val CURVES = DR_TARGET + 6 + 82
        const val CURVE_STRIDE = 1 + 2 * GradingCurves.MAX_POINTS
        const val CONTROL_COUNT = CURVES + 4 * CURVE_STRIDE + 1  // + LookControl.LocalToneBlacks
        const val DR_TARGET_MIN = 3f
        const val DR_TARGET_MAX = 12f

        /** A range in [DR_TARGET_MIN, DR_TARGET_MAX] stops. */
        fun normaliseTarget(v: Float): Float = v.coerceIn(DR_TARGET_MIN, DR_TARGET_MAX)

        fun fromJson(j: JSONObject): LookSettings {
            val d = LookSettings()
            fun f(key: String, fallback: Float) = j.optDouble(key, fallback.toDouble()).toFloat().takeIf { it.isFinite() } ?: fallback
            fun id(key: String) = j.optString(key).takeUnless { it.isBlank() || it == "null" }
            return LookSettings(
                tonemap = LookTonemap.entries.firstOrNull { it.name == j.optString("tonemap") } ?: d.tonemap,
                technicalLutId = id("technicalLutId"),
                chroma = f("chroma", d.chroma), vibrance = f("vibrance", d.vibrance),
                saturation = f("saturation", d.saturation), brilliance = f("brilliance", d.brilliance),
                sigmoidContrast = f("sigmoidContrast", d.sigmoidContrast), sigmoidSkew = f("sigmoidSkew", d.sigmoidSkew),
                filmicWhite = f("filmicWhite", d.filmicWhite), filmicBlack = f("filmicBlack", d.filmicBlack),
                filmicContrast = f("filmicContrast", d.filmicContrast),
                filmicLatitude = f("filmicLatitude", d.filmicLatitude),
                curvePreserve = j.optInt("curvePreserve", d.curvePreserve).coerceIn(0, 6),
                lookLutId = id("lookLutId"),
                lookLutStrength = f("lookLutStrength", d.lookLutStrength).coerceIn(0f, 1f),
                // Earlier builds stored 0 for "off": no automatic compression, Range back to its default.
                localToneAuto = if (j.has("dynamicRangeAuto")) j.optBoolean("dynamicRangeAuto", true)
                else f("dynamicRangeTarget", d.localToneTarget) > 0f,
                localToneTarget = f("dynamicRangeTarget", d.localToneTarget).takeIf { it > 0f }?.let(::normaliseTarget)
                    ?: d.localToneTarget,
                localToneShadows = f("dynamicRangeShadows", 0f).coerceIn(-100f, 100f),
                localToneHighlights = f("dynamicRangeHighlights", 0f).coerceIn(-100f, 100f),
                localToneDetail = f("dynamicRangeDetail", 0f).coerceIn(-100f, 100f),
                dehazeOn = if (j.has("dehazeOn")) j.optBoolean("dehazeOn") else f("dehaze", 0f) > 0f,
                dehaze = f("dehaze", d.dehaze).takeIf { it > 0f || j.has("dehazeOn") }?.coerceIn(0f, 1f) ?: d.dehaze,
                dehazeDistance = f("dehazeDistance", d.dehazeDistance).coerceIn(0f, 1f),
                daylight = j.optBoolean("daylight", false),
                // A look saved with the single "use in video" switch applies it to both tools.
                localToneInVideo = if (j.has("localToneInVideo")) j.optBoolean("localToneInVideo", true) else j.optBoolean("useInVideo", true),
                dehazeInVideo = if (j.has("dehazeInVideo")) j.optBoolean("dehazeInVideo", true) else j.optBoolean("useInVideo", true),
                curves = curvesFromJson(j.optJSONObject("curves")),
                baseCurve = tidyBaseCurve(j.optJSONArray("baseCurve")?.let { a -> (0 until a.length()).mapNotNull { i -> a.optJSONArray(i)?.let { p -> CurvePoint(p.optDouble(0, Double.NaN).toFloat(), p.optDouble(1, Double.NaN).toFloat()) } } } ?: emptyList()),
                agx = agxFromJson(j),
                filmOn = j.optBoolean("filmOn", false),
                film = com.rawr.camera.settings.preferences.FilmSimCodec.decodeLook(j.optString("film")) ?: d.film,
                filmPresetId = id("filmPresetId")
            ).let { look ->
                // Before the master switch an "off" look had no automatic compression and no sliders in use.
                if (j.has("localToneOn")) look.copy(localToneOn = j.optBoolean("localToneOn", true))
                else look.copy(localToneOn = look.localToneAuto || look.localToneShadows != 0f ||
                    look.localToneHighlights != 0f || look.localToneDetail != 0f)
            }.let { look ->
                // Looks saved with a level name: Soft / Medium / Strong / Off meant its target and no sliders.
                LocalToneLevel.entries.firstOrNull { it.name == j.optString("dynamicRange") }?.let(look::withLocalTone) ?: look
            }.withParams { c -> j.optDouble(c.key, Double.NaN).toFloat() }
        }

        private fun curvesFromJson(j: JSONObject?): GradingCurves {
            if (j == null) return GradingCurves()
            return listOf("l", "r", "g", "b").foldIndexed(GradingCurves()) { ch, acc, key ->
                val array = j.optJSONArray(key) ?: return@foldIndexed acc
                acc.with(ch, (0 until array.length()).mapNotNull { i ->
                    val p = array.optJSONArray(i) ?: return@mapNotNull null
                    CurvePoint(p.optDouble(0, Double.NaN).toFloat(), p.optDouble(1, Double.NaN).toFloat())
                })
            }
        }

        private fun curvesFromRecipe(at: (Int, Float) -> Float): GradingCurves =
            (0 until 4).fold(GradingCurves()) { acc, ch ->
                val base = CURVES + ch * CURVE_STRIDE
                val n = at(base, 0f).toInt().coerceIn(0, GradingCurves.MAX_POINTS)
                if (n < 2) acc
                else acc.with(ch, (0 until n).map { k -> CurvePoint(at(base + 1 + 2 * k, 0f), at(base + 2 + 2 * k, 0f)) })
            }

        private fun agxFromJson(j: JSONObject): AgxLookData? {
            val preset = AgxPreset.entries.firstOrNull { it.name == j.optString("agxPreset") } ?: return null
            val stored = j.optJSONObject("agxValues") ?: return AgxLookData(preset, preset.defaults)
            val values = AgxCatalog.all.fold(preset.defaults) { acc, spec ->
                val v = stored.optDouble(spec.jsonKey, Double.NaN)
                if (v.isNaN()) acc else acc.with(spec.parameter, v.toFloat())
            }
            return AgxLookData(preset, AgxCatalog.sanitized(values, preset.defaults))
        }

        /** [read] per appended control; missing / non-finite values keep the default. */
        private fun LookSettings.withParams(read: (LookControl) -> Float): LookSettings =
            LookControl.entries.fold(this) { look, c -> look.with(c, read(c)) }

        /**
         * A capture recipe's look ("lookControls", "lookLut") with the render profile it was captured with
         * (AgX / Technical LUT live in the profile, the shader tonemaps in the controls).
         */
        fun fromRecipe(controls: String, lookLut: String?, profile: ColorRenderProfile, importedId: String?): LookSettings {
            val c = controls.split(',').mapNotNull { it.trim().toFloatOrNull() }
            val d = LookSettings()
            fun at(i: Int, fallback: Float) = c.getOrNull(i)?.takeIf { it.isFinite() } ?: fallback
            val tonemap = when (profile) {
                ColorRenderProfile.AgX -> LookTonemap.AgX
                ColorRenderProfile.UserLut -> LookTonemap.TechnicalLut
                else -> LookTonemap.entries.firstOrNull { it.shaderKind != 0 && it.shaderKind == at(0, 0f).toInt() }
                    ?: LookTonemap.Ntrl
            }
            return LookSettings(
                tonemap = tonemap,
                technicalLutId = importedId.takeIf { tonemap == LookTonemap.TechnicalLut },
                chroma = at(1, d.chroma), vibrance = at(2, d.vibrance), saturation = at(3, d.saturation),
                brilliance = at(4, d.brilliance),
                sigmoidContrast = at(5, d.sigmoidContrast), sigmoidSkew = at(6, d.sigmoidSkew),
                filmicWhite = at(7, d.filmicWhite), filmicBlack = at(8, d.filmicBlack),
                filmicContrast = at(9, d.filmicContrast), filmicLatitude = at(10, d.filmicLatitude),
                curvePreserve = at(11, d.curvePreserve.toFloat()).toInt().coerceIn(0, 6),
                lookLutId = lookLut?.takeUnless { it.isBlank() || it == "null" },
                lookLutStrength = at(LOOK_LUT_STRENGTH, d.lookLutStrength).coerceIn(0f, 1f),
                // Target 0 with no sliders is a look with Local tone off (what the recipe holds is what ran).
                localToneAuto = at(DR_TARGET, d.localToneTarget) > 0f ||
                    (at(DR_TARGET + 1, 0f) == 0f && at(DR_TARGET + 2, 0f) == 0f && at(DR_TARGET + 3, 0f) == 0f),
                localToneTarget = at(DR_TARGET, d.localToneTarget).takeIf { it > 0f }?.let(::normaliseTarget)
                    ?: d.localToneTarget,
                localToneOn = at(DR_TARGET, d.localToneTarget) > 0f || at(DR_TARGET + 1, 0f) != 0f || at(DR_TARGET + 2, 0f) != 0f ||
                    at(DR_TARGET + 3, 0f) != 0f,
                localToneShadows = at(DR_TARGET + 1, 0f).coerceIn(-100f, 100f),
                localToneHighlights = at(DR_TARGET + 2, 0f).coerceIn(-100f, 100f),
                localToneDetail = at(DR_TARGET + 3, 0f).coerceIn(-100f, 100f),
                dehazeOn = at(DR_TARGET + 4, 0f) > 0f,
                dehaze = at(DR_TARGET + 4, 0f).takeIf { it > 0f }?.coerceIn(0f, 1f) ?: d.dehaze,
                dehazeDistance = at(DR_TARGET + 5, d.dehazeDistance).coerceIn(0f, 1f)
            ).copy(curves = curvesFromRecipe(::at), baseCurve = tidyBaseCurve((0 until at(12, 0f).toInt().coerceIn(0, BASE_CURVE_MAX)).map { k -> CurvePoint(at(13 + 2 * k, 0f), at(14 + 2 * k, 0f)) })).withParams { c -> at(c.index, c.default) }
        }

        /**
         * The look matching today's photo rendering (migration of existing settings): RAWR NTRL, sRGB and Rec.709 -> RAWR NTRL;
         * AgX -> AgX; an imported LUT that takes screen values -> RAWR NTRL with it as the Look LUT; any other
         * imported LUT (log / scene input) -> Technical LUT. Render exposure stays in the profile tone; the old
         * tone sliders have no look engine counterpart.
         */
        fun migrate(v: SettingsValues): LookSettings {
            val lut = v.userLutProfiles.firstOrNull { it.id == v.selectedUserLutProfileId }
            val migrated = when {
                v.colorRenderProfile == ColorRenderProfile.AgX ->
                    LookSettings(tonemap = LookTonemap.AgX, agx = AgxLookData(v.agxPreset, v.agxValuesFor(v.agxPreset)))
                v.colorRenderProfile == ColorRenderProfile.UserLut && lut != null ->
                    if (lut.isScreenLut()) LookSettings(lookLutId = lut.id)
                    else LookSettings(tonemap = LookTonemap.TechnicalLut, technicalLutId = lut.id)
                else -> LookSettings()
            }
            // Film simulation switched on in the app's own settings moves into the look with its values and stock.
            return if (v.filmSimEnabled) migrated.copy(filmOn = true, film = v.filmSimLook, filmPresetId = v.selectedFilmPresetId)
            else migrated
        }
    }
}

/**
 * darktable sigmoid's built-in presets (src/iop/sigmoid.c init_presets; native tonemappers::sigmoid::preset): each sets
 * the whole module. Base primaries are always the working profile (Rec.2020) here, which "smooth" asks for anyway.
 */
enum class SigmoidPreset(
    val label: String, val contrast: Float, val skew: Float, val rgbRatio: Boolean, val huePreservation: Float,
    val inset: List<Float> = listOf(0f, 0f, 0f), val rotationDeg: List<Float> = listOf(0f, 0f, 0f)
) {
    SceneReferredDefault("scene-referred default", 1.5f, 0f, false, 100f),
    NeutralGray("neutral gray", 1.22f, 0.65f, false, 100f),
    Aces100NitLike("ACES 100-nit like", 1.6f, -0.2f, false, 0f),
    Reinhard("Reinhard", 1f, 0f, true, 0f),
    Smooth("smooth", 1.5f, -0.2f, false, 0f, listOf(10f, 10f, 15f), listOf(2f, -1f, -3f))
}

fun LookSettings.withSigmoidPreset(p: SigmoidPreset): LookSettings {
    val insets = listOf(LookControl.SigmoidRedInset, LookControl.SigmoidGreenInset, LookControl.SigmoidBlueInset)
    val rotations = listOf(LookControl.SigmoidRedRotation, LookControl.SigmoidGreenRotation, LookControl.SigmoidBlueRotation)
    var look = copy(sigmoidContrast = p.contrast, sigmoidSkew = p.skew)
        .with(LookControl.SigmoidWhite, 100f).with(LookControl.SigmoidBlack, 0.0152f)
        .with(LookControl.SigmoidMethod, if (p.rgbRatio) 1f else 0f)
        .with(LookControl.SigmoidHuePreservation, p.huePreservation)
        .with(LookControl.SigmoidPurity, 0f)
    for (k in 0..2) look = look.with(insets[k], p.inset[k]).with(rotations[k], p.rotationDeg[k])
    return look
}

/** Screen in (display-encoded input): usable as a Look LUT after the tonemap. Otherwise a Technical LUT. */
fun ImportedLutProfile.isScreenLut(): Boolean =
    inputGamut == LutGamut.SRgbRec709 &&
        inputTransfer in setOf(LutTransfer.SRgb, LutTransfer.Gamma22, LutTransfer.Gamma24, LutTransfer.Rec709)
