package com.rawr.camera.ui

import com.rawr.camera.i18n.tr

import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableLongStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.rawr.camera.architecture.CaptureDispatch
import com.rawr.camera.model.CaptureMode
import com.rawr.camera.model.CaptureUiState
import com.rawr.camera.model.FocusMode
import com.rawr.camera.night.NightMotion
import com.rawr.camera.night.NightPlan
import com.rawr.camera.night.NightPlanner
import com.rawr.camera.night.NightRun
import com.rawr.camera.night.NightSettings
import kotlinx.coroutines.delay

/**
 * The lens ASTRO goes to: the 1x (its large sensor at f/1.67) on DCG where the phone has it, else as it comes ("1x Normal", or
 * "1x" on the phones that name it so). Paulo, Dec 29.
 */
internal fun astroLens(lenses: List<com.rawr.camera.model.LensCapability>): String? =
    listOf("1x DCG", "1x Normal", "1x").firstNotNullOfOrNull { id -> lenses.firstOrNull { it.id.equals(id, ignoreCase = true) }?.id }

/** Gyro rate under which the phone counts as on a tripod (about 0.9 deg/s), and for how long. */
private const val STEADY_RAD_S = 0.016
private const val STEADY_HOLD_MS = 1500L

/**
 * Rawr 17U fork: the NIGHT panel at the top of the picture. Night mode, its planner and run are from apos-fandango's
 * rawr-xiaomi14u (Dec 4-5); this panel is this fork's own layout of it:
 * - A row of chips at the foot of the picture: PLAN (AUTO / LOW LIGHT / ASTRO), TIME (AUTO, 30 s - 6 min), what the
 *   press will take (frames x frame shutter, ISO, total) and STEADY / TRIPOD from the gyro.
 * - During a run: the frame being taken, the time left and the shot; the screen at its lowest brightness. The shutter is a stop
 *   square (the frames in are merged).
 * - ASTRO moves to the 1x (on DCG where there is one) and sets focus to infinity; AF comes back when Astro (or NIGHT) goes.
 */
@Composable
internal fun NightPanel(state: CaptureUiState, dispatch: CaptureDispatch, modifier: Modifier = Modifier, fill: Boolean = false) {
    val nightOn by NightSettings.modeOn.collectAsState()
    val night = nightOn && state.captureMode == CaptureMode.Photo
    val context = LocalContext.current
    remember(context) { NightSettings.init(context) }
    val plan by NightSettings.plan.collectAsState()
    val timeS by NightSettings.timeS.collectAsState()
    val run by NightRun.run.collectAsState()
    val motion by NightMotion.reading.collectAsState()
    val maxShutterS by NightSettings.maxShutterS.collectAsState()
    val maxIso by NightSettings.maxIso.collectAsState()

    NightSteadyEffect(night)
    val long = plan.family == com.rawr.camera.night.NightFamily.Motion
    NightAstroEffect(plan.takeIf { night }, state, dispatch)
    val trails by NightRun.trails.collectAsState()
    NightDimEffect(night && run != null && !long)  // LONG keeps the screen's brightness (as apos-fandango's)
    if (!night) return

    val meterS = NightPlanner.parseShutterLabel(state.exposureApplied.shutter?.displayLabel)
    val meterIso = state.exposureApplied.iso?.displayLabel?.filter { it.isDigit() }?.toIntOrNull()
    val shot = run?.shot ?: if (meterS != null && meterIso != null && meterIso > 0)
        NightPlanner.plan(plan, timeS, 1.67, meterS, meterIso, maxShutterS,
            NightSettings.meterAtLimit(meterS, meterIso, maxIso),
            meterIso.takeIf { NightSettings.isoByHand(state.exposureControl.mode) }) else null

    var nowMs by remember { mutableLongStateOf(android.os.SystemClock.uptimeMillis()) }
    if (run != null) LaunchedEffect(run?.startedAtMs) {
        var tick = 0
        while (true) {
            nowMs = android.os.SystemClock.uptimeMillis()
            // STAR TRAILS stops by itself when the phone gets hot: the battery's temperature, every 5 s.
            if (tick++ % 10 == 0) runCatching {
                context.registerReceiver(null, android.content.IntentFilter(android.content.Intent.ACTION_BATTERY_CHANGED))
                    ?.getIntExtra(android.os.BatteryManager.EXTRA_TEMPERATURE, Int.MIN_VALUE)
                    ?.takeIf { it != Int.MIN_VALUE }?.let { NightRun.phoneTempC = it / 10f }
            }
            delay(500)
        }
    }
    // Rawr 17U fork (Paulo, Dec 25): during a run the picture is free; the time and the figures are at the shutter
    // (NightRunReadout.kt).
    if (nightRunAtShutter(state.captureLayout)) return

    // Paulo (Dec 6): a row of chips at the foot of the picture, just above the values, in the VIEW sheet's style (value
    // over name); held sideways each chip's text turns, as the values row's do.
    val o = state.orientation
    // Under the picture: across its width as the FILM sheet, its cells sharing the row (Paulo, Dec 13: the row was a
    // small box, out of proportion with the sheets, and a little higher than them).
    androidx.compose.runtime.CompositionLocalProvider(LocalChipFill provides fill) {
    Row(
        modifier
            .then(if (fill) Modifier.fillMaxWidth().padding(horizontal = CaptureDimens.CompactParamRowEdgeInset) else Modifier)
            .flatSheet(androidx.compose.foundation.shape.RoundedCornerShape(14.dp), Color.Black.copy(alpha = .66f))
            .testTag("night_panel")
            .padding(6.dp),
        horizontalArrangement = Arrangement.spacedBy(if (DockLayout.on) 0.dp else 6.dp),
        verticalAlignment = Alignment.CenterVertically
    ) {
        val r = run
        if (r == null) {
            // LONG (from apos-fandango's rawr-xiaomi14u): EFFECT (Smooth / Light trails) and LENGTH; the shot chip says
            // when Light trails can't run (too bright), and the last chip HANDHELD for daylight's short Smooth frames.
            NightChip(plan.label.replace("LOW LIGHT", "LOW LT").replace("STAR TRAILS", "TRAILS"), if (long) "EFFECT" else "PLAN",
                long || plan != NightPlan.Auto, o, "night_plan", choices = {
                    NightPlan.of(NightSettings.family.value).map { p ->
                        ChoiceItem(p.label.replace("LOW LIGHT", "LOW LT").replace("STAR TRAILS", "TRAILS"), "", p == plan,
                            "night_plan_${p.name}") { NightSettings.setPlan(p) }
                    }
                }) {
                NightSettings.cyclePlan()
            }
            NightChip(NightSettings.timeLabel(timeS), if (long) "LENGTH" else "TIME", long || timeS > 0, o, "night_time",
                choices = {
                    NightPlanner.times(plan).map { t ->
                        ChoiceItem(NightSettings.timeLabel(t), "", t == timeS, "night_time_$t") { NightSettings.setTime(t) }
                    }
                }) {
                NightSettings.cycleTime()
            }
            if (shot?.tooBright == true) NightChip("TOO BRIGHT", "NEEDS THE DARK", false, o, "night_shot", width = 92.dp,
                valueColor = Color(0xFFFFB347))
            else NightChip(
                shot?.let { NightPlanner.shotLabel(it) } ?: "—",
                shot?.let { "ISO ${it.iso} · ${when {
                    it.frames <= 0 -> "∞"
                    // STAR TRAILS: the real length (frames plus the time between them), not just the exposures.
                    it.plan == NightPlan.StarTrails -> "~" + NightPlanner.durationLabel(NightPlanner.trailsWallS(it))
                    else -> NightPlanner.durationLabel(it.totalS)
                }}" } ?: "METERING",
                false, o, "night_shot", width = 92.dp
            )
            if (shot?.handheld == true) NightChip("HANDHELD", "HOLD STILL", false, o, "night_steady", width = 78.dp,
                valueColor = Color(0xFF7BD88F))
            else NightChip(
                if (motion.steady) "STEADY" else "TRIPOD",
                if (motion.steady) "OK" else "NEEDED",
                false, o, "night_steady",
                valueColor = if (motion.steady) Color(0xFF7BD88F) else Color(0xFFFFB347)
            )
        } else if (r.shot.plan == NightPlan.StarTrails) {
            // STAR TRAILS: the frames in, the time since the press, the shot; SAVING once it ends.
            val t = trails
            val elapsedS = ((nowMs - r.startedAtMs) / 1000.0).coerceAtLeast(0.0)
            NightChip(
                when {
                    t?.finishing == true -> "SAVING"
                    r.stopping -> "STOP"
                    r.shot.frames > 0 -> "${t?.frames ?: 0}/${r.shot.frames}"
                    else -> "${t?.frames ?: 0}"
                },
                "FRAME", true, o, "night_frame"
            )
            // Rawr 17U fork (Dec 19): with the run's real length next to it ("3:20 / ~11:48"), as TIME counts exposures.
            NightChip(
                if (r.shot.frames > 0) NightPlanner.durationLabel(elapsedS) + " / ~" +
                    NightPlanner.durationLabel(NightPlanner.trailsWallS(r.shot)) else NightPlanner.durationLabel(elapsedS),
                "ELAPSED", false, o, "night_elapsed", width = if (r.shot.frames > 0) 92.dp else 64.dp)
            NightChip(NightPlanner.shotLabel(r.shot), "ISO ${r.shot.iso}", false, o, "night_shot", width = 92.dp)
        } else {
            val s = r.shot
            val elapsedS = ((nowMs - r.startedAtMs) / 1000.0).coerceAtLeast(0.0)
            val frame = (elapsedS / maxOf(s.frameShutterS, NightPlanner.VIEWFINDER_FRAME_S)).toInt().coerceIn(0, s.frames - 1) + 1
            val leftS = (s.totalS - elapsedS).coerceAtLeast(0.0)
            NightChip(
                when {
                    r.stopping -> "STOP"
                    r.acquired -> "MERGE"
                    else -> "$frame/${s.frames}"
                },
                "FRAME", true, o, "night_frame"
            )
            NightChip(NightPlanner.durationLabel(leftS), "LEFT", false, o, "night_left")
            NightChip(NightPlanner.shotLabel(s), "ISO ${s.iso}", false, o, "night_shot", width = 92.dp)
        }
    }
    }
}

/**
 * Rawr 17U fork: the BURST row (Photo with DRIVE on BURST; burst/BurstDrive), where NIGHT's row sits: FRAMES and FPS,
 * the time it takes; during a burst the count. The last burst's result stays in the third chip until the next.
 */
@Composable
internal fun BurstPanel(state: CaptureUiState, modifier: Modifier = Modifier, fill: Boolean = false,
                        dispatch: CaptureDispatch? = null) {
    val nightOn by NightSettings.modeOn.collectAsState()
    val on by com.rawr.camera.burst.BurstDrive.on.collectAsState()
    val panoOn by com.rawr.camera.pano.PanoMode.on.collectAsState()
    if (!on || nightOn || panoOn || state.captureMode != CaptureMode.Photo) return
    val frames by com.rawr.camera.burst.BurstDrive.frames.collectAsState()
    val fps by com.rawr.camera.burst.BurstDrive.fps.collectAsState()
    val intervalOn by com.rawr.camera.burst.BurstDrive.intervalOn.collectAsState()
    val intervalS by com.rawr.camera.burst.BurstDrive.intervalS.collectAsState()
    val intervalFrames by com.rawr.camera.burst.BurstDrive.intervalFrames.collectAsState()
    val run by com.rawr.camera.burst.BurstDrive.run.collectAsState()
    val last by com.rawr.camera.burst.BurstDrive.last.collectAsState()
    val o = state.orientation
    // Under the picture: across its width as the FILM sheet, its cells sharing the row (Paulo, Dec 13: the row was a
    // small box, out of proportion with the sheets, and a little higher than them).
    androidx.compose.runtime.CompositionLocalProvider(LocalChipFill provides fill) {
    Row(
        modifier
            .then(if (fill) Modifier.fillMaxWidth().padding(horizontal = CaptureDimens.CompactParamRowEdgeInset) else Modifier)
            .flatSheet(androidx.compose.foundation.shape.RoundedCornerShape(14.dp), Color.Black.copy(alpha = .66f))
            .testTag("burst_panel")
            .padding(6.dp),
        horizontalArrangement = Arrangement.spacedBy(if (DockLayout.on) 0.dp else 6.dp),
        verticalAlignment = Alignment.CenterVertically
    ) {
        val r = run
        val bracketOn by com.rawr.camera.burst.BurstDrive.bracketOn.collectAsState()
        val combineKind by com.rawr.camera.burst.BurstDrive.combineKind.collectAsState()
        if (combineKind != 0) {
            // Rawr 17U fork: DOUBLE / DIPTYCH (burst/CombineDrive): which photo of the two is next, and CANCEL once the
            // first is in; the last set's result for a few seconds.
            val cr by com.rawr.camera.burst.CombineDrive.run.collectAsState()
            val cLast by com.rawr.camera.burst.CombineDrive.last.collectAsState()
            var showLast by remember { androidx.compose.runtime.mutableStateOf(false) }
            androidx.compose.runtime.LaunchedEffect(cLast) {
                showLast = cLast.isNotEmpty()
                if (showLast) { delay(4000); showLast = false }
            }
            val c = cr?.takeIf { it.kind == combineKind }
            NightChip(com.rawr.camera.burst.CombineDrive.name(combineKind), "DRIVE", true, o, "combine_kind", width = 92.dp)
            NightChip(if (c?.busy == true) "…" else "${(c?.taken ?: 0) + 1}/2", "PHOTO", c != null, o, "combine_photo")
            if (c != null && !c.busy && dispatch != null) NightChip("CANCEL", "SET", false, o, "combine_cancel") {
                dispatch(com.rawr.camera.architecture.CancelCombine)
            }
            else NightChip(if (showLast) cLast else if (combineKind == com.rawr.camera.burst.CombineDrive.DOUBLE) "RAW" else "½ + ½",
                if (showLast) "LAST" else if (combineKind == com.rawr.camera.burst.CombineDrive.DOUBLE) "BLEND" else "FRAMES",
                showLast, o, "combine_info", width = 96.dp)
        } else if (bracketOn) {
            // BRACKET: photos in the set and the step between them; the set is centred on the meter.
            val bracketFrames by com.rawr.camera.burst.BurstDrive.bracketFrames.collectAsState()
            val stepThirds by com.rawr.camera.burst.BurstDrive.bracketStepThirds.collectAsState()
            if (r == null) {
                NightChip("$bracketFrames", "FRAMES", true, o, "bracket_frames", choices = {
                    com.rawr.camera.burst.BurstDrive.BRACKET_FRAMES.map { n -> ChoiceItem("$n", "", n == bracketFrames, "bracket_frames_$n") { com.rawr.camera.burst.BurstDrive.setBracketFrames(n) } }
                }) { com.rawr.camera.burst.BurstDrive.cycleBracketFrames() }
                NightChip(com.rawr.camera.burst.BurstDrive.stepLabel(stepThirds) + " EV", "STEP", true, o, "bracket_step", choices = {
                    com.rawr.camera.burst.BurstDrive.BRACKET_STEPS.map { s ->
                        ChoiceItem(com.rawr.camera.burst.BurstDrive.stepLabel(s) + " EV", "", s == stepThirds, "bracket_step_$s") { com.rawr.camera.burst.BurstDrive.setBracketStep(s) }
                    }
                }) {
                    com.rawr.camera.burst.BurstDrive.cycleBracketStep()
                }
                // CENTRE moves the set off the meter; HDR turns the in-camera merge off (the DNGs stay either way).
                val shiftThirds by com.rawr.camera.burst.BurstDrive.bracketShiftThirds.collectAsState()
                val hdrMode by com.rawr.camera.burst.BurstDrive.bracketHdrMode.collectAsState()
                NightChip(com.rawr.camera.burst.BurstDrive.shiftLabel(shiftThirds), "CENTRE", shiftThirds != 0, o, "bracket_centre", choices = {
                    com.rawr.camera.burst.BurstDrive.BRACKET_SHIFTS.sorted().map { s ->
                        ChoiceItem(com.rawr.camera.burst.BurstDrive.shiftLabel(s), "", s == shiftThirds, "bracket_centre_$s") { com.rawr.camera.burst.BurstDrive.setBracketShift(s) }
                    }
                }) {
                    com.rawr.camera.burst.BurstDrive.cycleBracketShift()
                }
                NightChip(com.rawr.camera.burst.BurstDrive.HDR_MODES[hdrMode], "HDR", hdrMode != 0, o, "bracket_hdr", choices = {
                    com.rawr.camera.burst.BurstDrive.HDR_MODES.mapIndexed { i, m -> ChoiceItem(m, "", i == hdrMode, "bracket_hdr_$i") { com.rawr.camera.burst.BurstDrive.setBracketHdr(i) } }
                }) {
                    com.rawr.camera.burst.BurstDrive.cycleBracketHdr()
                }
                // Press and hold RANGE to see a frame of the set in the viewfinder, darkest at its left end, brightest
                // at its right; slide along it for the others (Oleg Seknin's idea, after apos-fandango's ruler).
                var previewEv by remember { androidx.compose.runtime.mutableStateOf<Double?>(null) }
                val evs = com.rawr.camera.burst.BurstDrive.bracketEvs()
                fun evLabel(v: Double): String {
                    val t = "%.1f".format(java.util.Locale.ROOT, kotlin.math.abs(v)).removeSuffix(".0")
                    return (if (v > 0) "+" else if (v < 0) "−" else "") + t + " EV"
                }
                val shownEv = previewEv
                // A set's result shows a few seconds in the ruler's title, then the ruler is back as it was.
                var showLast by remember { androidx.compose.runtime.mutableStateOf(false) }
                androidx.compose.runtime.LaunchedEffect(last) {
                    showLast = last.isNotEmpty()
                    if (showLast) { delay(4000); showLast = false }
                }
                // Paulo (Dec 13): the chip had no sign it could be held; now a small ruler, a tick per photo of the
                // set (the 0 EV one taller), its ends' EVs under it; held: PREVIEW, a dot on the frame and its EV.
                val selected = shownEv?.let { e -> evs.indexOfFirst { it == e } }?.takeIf { it >= 0 }
                NightChip(
                    "", "", shownEv != null, o, "bracket_range", width = 96.dp,
                    ruler = RangeRuler(
                        evs = evs,
                        selected = selected,
                        title = if (shownEv != null) "PREVIEW" else if (showLast) last else "HOLD · SLIDE",
                        caption = if (shownEv != null) evLabel(shownEv) else null,
                        ends = evs.firstOrNull()?.let { evLabel(it).removeSuffix(" EV") } to evs.lastOrNull()?.let { evLabel(it).removeSuffix(" EV") }
                    ),
                    onPress = if (dispatch == null) null else { fraction ->
                        val ev = fraction?.let { evs[(it * evs.size).toInt().coerceIn(0, evs.lastIndex)] }
                        if (ev != previewEv) {
                            previewEv = ev
                            dispatch(com.rawr.camera.architecture.PreviewBracketFrame(ev))
                        }
                    }
                )
            } else {
                NightChip(if (r.stopping) "STOP" else "${r.kept}/${r.total}", "FRAME", true, o, "bracket_frame", width = 92.dp)
                NightChip("TAP", "TO STOP", false, o, "bracket_stop")
            }
        } else if (r == null) {
            // INTERVAL has its own count, with 600 and ∞ (until stopped).
            if (intervalOn) NightChip(com.rawr.camera.burst.BurstDrive.framesLabel(intervalFrames), "FRAMES", true, o,
                "interval_frames", choices = {
                    com.rawr.camera.burst.BurstDrive.INTERVAL_FRAMES.map { n ->
                        ChoiceItem(com.rawr.camera.burst.BurstDrive.framesLabel(n), "", n == intervalFrames, "interval_frames_$n") { com.rawr.camera.burst.BurstDrive.setIntervalFrames(n) }
                    }
                }) { com.rawr.camera.burst.BurstDrive.cycleIntervalFrames() }
            else NightChip("$frames", "FRAMES", true, o, "burst_frames", choices = {
                com.rawr.camera.burst.BurstDrive.FRAMES.map { n -> ChoiceItem("$n", "", n == frames, "burst_frames_$n") { com.rawr.camera.burst.BurstDrive.setFrames(n) } }
            }) { com.rawr.camera.burst.BurstDrive.cycleFrames() }
            // INTERVAL: EVERY n seconds in FPS's place.
            if (intervalOn) NightChip("$intervalS S", "EVERY", true, o, "burst_every", choices = {
                com.rawr.camera.burst.BurstDrive.INTERVALS.map { s -> ChoiceItem("$s S", "", s == intervalS, "burst_every_$s") { com.rawr.camera.burst.BurstDrive.setInterval(s) } }
            }) { com.rawr.camera.burst.BurstDrive.cycleInterval() }
            else NightChip("$fps", "FPS", true, o, "burst_fps", choices = {
                com.rawr.camera.burst.BurstDrive.SPEEDS.map { s -> ChoiceItem("$s", "", s == fps, "burst_fps_$s") { com.rawr.camera.burst.BurstDrive.setFps(s) } }
            }) { com.rawr.camera.burst.BurstDrive.cycleFps() }
            NightChip(if (intervalOn && intervalFrames <= 0) "∞"
                else NightPlanner.durationLabel(if (intervalOn) intervalFrames * intervalS.toDouble() else frames / fps.toDouble()),
                "RAW", false, o, "burst_info")
            // The viewer; after a burst it reads what the burst kept ("300 frames").
            val viewerContext = LocalContext.current
            NightChip(if (last.isNotEmpty()) last else "OPEN", "BURSTS", last.isNotEmpty(), o, "burst_viewer", width = 96.dp) {
                com.rawr.camera.burst.BurstViewerActivity.open(viewerContext)
            }
        } else {
            NightChip(if (r.stopping) "STOP" else "${r.kept}/${com.rawr.camera.burst.BurstDrive.framesLabel(r.total)}", "FRAME",
                true, o, "burst_frame", width = 92.dp)
            if (intervalOn) NightChip("$intervalS S", "EVERY", false, o, "burst_every")
            else NightChip("$fps", "FPS", false, o, "burst_fps")
            NightChip("TAP", "TO STOP", false, o, "burst_stop")
        }
    }
    }
}

/** The NIGHT / BURST row spans the picture's width (its cells share it). */
private val LocalChipFill = androidx.compose.runtime.staticCompositionLocalOf { false }

/** A NIGHT chip: value over name, as the VIEW sheet's chips; null [onClick] for a readout. */
@Composable
private fun androidx.compose.foundation.layout.RowScope.NightChip(
    value: String,
    label: String,
    active: Boolean,
    o: com.rawr.camera.model.Orientation,
    tag: String,
    width: androidx.compose.ui.unit.Dp = 64.dp,
    valueColor: Color? = null,
    /** Press and hold: where the finger is along the chip (0 left … 1 right), null at the release. */
    onPress: ((Float?) -> Unit)? = null,
    /** Drawn as a ruler instead of value over name (BRACKET's RANGE). */
    ruler: RangeRuler? = null,
    /** Rawr 17U fork: the chip's values to pick from (a tap opens them, Choices.kt), instead of [onClick]. */
    choices: (() -> List<ChoiceItem>)? = null,
    onClick: (() -> Unit)? = null
) {
    val haptics = LocalCaptureHaptics.current
    var choicesOpen by remember { androidx.compose.runtime.mutableStateOf(false) }
    val tapAction: (() -> Unit)? = if (choices != null) {
        { if (openChoices(tag, label, choices())) choicesOpen = true }
    } else onClick
    // A long press explains the chip, as the other rows' keys do (Paulo, Dec 13); RANGE's hold is its preview.
    val showHelp = rememberControlHelp()
    val help = if (onPress == null) chipHelp(tag, label) else null
    val latestPress = androidx.compose.runtime.rememberUpdatedState(onPress)
    androidx.compose.foundation.layout.Box(
        Modifier
            // Across the picture: the cells share the row by their widths; otherwise fixed widths.
            .then(if (LocalChipFill.current) Modifier.weight(width.value) else Modifier.width(width))
            .height(48.dp)
            // Dock layout: a cell like the rest (name over value, a hairline, white when set), no chip.
            .then(if (DockLayout.on) Modifier.dockCell(false) else Modifier.viewfinderChip(active = active))
            .testTag(tag)
            .then(
                if (tapAction != null) Modifier.captureCombinedClickable(
                    shape = CaptureTextRippleShape,
                    onLongClickLabel = if (help != null) "Explain" else null,
                    onLongClick = help?.let { h -> { showHelp(h) } },
                    // A double tap puts the chip back to its first value, as the other rows' keys do (Paulo, Dec 13).
                    onDoubleClick = chipReset(tag)?.let { reset -> { haptics.selection(); reset() } }
                ) {
                    haptics.selection()
                    tapAction()
                } else if (help != null) Modifier.captureCombinedClickable(
                    shape = CaptureTextRippleShape, onLongClickLabel = "Explain", onLongClick = { showHelp(help) }
                ) {} else Modifier
            )
            .then(
                if (onPress != null) Modifier.pointerInput(Unit) {
                    // The latest [onPress] (the set's EVs change with FRAMES / STEP / CENTRE while the chip stays).
                    val press: (Float?) -> Unit = { latestPress.value?.invoke(it) }
                    awaitEachGesture {
                        val down = awaitFirstDown()
                        haptics.selection()
                        press((down.position.x / size.width).coerceIn(0f, 1f))
                        try {
                            while (true) {
                                val event = awaitPointerEvent()
                                val change = event.changes.firstOrNull { it.id == down.id } ?: break
                                if (!change.pressed) break
                                press((change.position.x / size.width).coerceIn(0f, 0.999f))
                                change.consume()
                            }
                        } finally {
                            press(null)
                        }
                    }
                } else Modifier
            ),
        contentAlignment = Alignment.Center
    ) {
        if (choices != null) ChoiceMenu(choicesOpen, { choicesOpen = false }, label, choices(), o)
        if (ruler != null) RangeRulerContent(ruler, o)
        else if (DockLayout.on) Column(Modifier.uprightInLandscape(o).dockDot(active), horizontalAlignment = Alignment.CenterHorizontally) {
            Text(tr(label), color = overPicture(DockLayout.Label), fontFamily = CaptureMono, fontWeight = FontWeight.SemiBold,
                fontSize = 7.5.sp, maxLines = 1, softWrap = false)
            Text(tr(value), color = valueColor ?: if (active) DockLayout.AccentText else overPicture(DockLayout.Idle), fontFamily = CaptureMono,
                fontWeight = FontWeight.SemiBold, fontSize = 12.sp, maxLines = 1, softWrap = false)
        } else Column(Modifier.uprightInLandscape(o), horizontalAlignment = Alignment.CenterHorizontally) {
            Text(
                tr(value),
                color = valueColor ?: if (active) CaptureColors.AccentSoft else Color.White.copy(alpha = .95f),
                fontFamily = CaptureMono,
                fontWeight = FontWeight.Bold,
                fontSize = 12.sp,
                maxLines = 1,
                style = ViewfinderTextStyle
            )
            Text(
                tr(label),
                color = Color.White.copy(alpha = .6f),
                fontFamily = CaptureMono,
                fontWeight = FontWeight.SemiBold,
                fontSize = 8.sp,
                maxLines = 1,
                style = ViewfinderTextStyle
            )
        }
    }
}

/** The gyro as NIGHT reads it: STEADY after [STEADY_HOLD_MS] under [STEADY_RAD_S] (NightMotion). */
@Composable
private fun NightSteadyEffect(active: Boolean) {
    val context = LocalContext.current
    DisposableEffect(active) {
        val manager = context.getSystemService(android.content.Context.SENSOR_SERVICE) as? SensorManager
        val gyro = manager?.getDefaultSensor(Sensor.TYPE_GYROSCOPE)
        if (!active || manager == null || gyro == null) {
            NightMotion.update(NightMotion.Reading())
            return@DisposableEffect onDispose { }
        }
        var smoothed = 0.0
        var stillSinceMs = -1L
        val listener = object : SensorEventListener {
            override fun onSensorChanged(event: SensorEvent) {
                val (x, y, z) = Triple(event.values[0].toDouble(), event.values[1].toDouble(), event.values[2].toDouble())
                val rate = kotlin.math.sqrt(x * x + y * y + z * z)
                smoothed = smoothed * .9 + rate * .1
                val now = android.os.SystemClock.uptimeMillis()
                if (smoothed < STEADY_RAD_S) { if (stillSinceMs < 0) stillSinceMs = now } else stillSinceMs = -1L
                val steady = stillSinceMs >= 0 && now - stillSinceMs >= STEADY_HOLD_MS
                val last = NightMotion.reading.value
                if (last.steady != steady || kotlin.math.abs((last.shakeRadS ?: 0.0) - smoothed) > .002)
                    NightMotion.update(NightMotion.Reading(steady, smoothed))
            }
            override fun onAccuracyChanged(sensor: Sensor?, accuracy: Int) = Unit
        }
        manager.registerListener(listener, gyro, SensorManager.SENSOR_DELAY_GAME)
        onDispose {
            manager.unregisterListener(listener)
            NightMotion.update(NightMotion.Reading())
        }
    }
}

/** What ASTRO / STAR TRAILS do with the lens and the focus now. */
internal enum class NightFocusStep { None, ToAstroLens, Infinity, BackToAf }

/**
 * [stars]: ASTRO or STAR TRAILS is on. [move]: ASTRO was just picked and another lens is in use. [set]: this camera's focus was
 * put at infinity since; a focus set by hand after that stays. [held]: it was, and AF has not come back (each camera keeps its
 * own focus, over all the variants of its lens).
 */
internal fun nightFocusStep(stars: Boolean, move: Boolean, manualFocus: Boolean, set: Boolean, held: Boolean): NightFocusStep = when {
    stars && move -> NightFocusStep.ToAstroLens
    stars && manualFocus && !set -> NightFocusStep.Infinity
    !stars && held && manualFocus -> NightFocusStep.BackToAf
    else -> NightFocusStep.None
}

/**
 * ASTRO goes to the 1x once, when it is picked ([astroLens]); a lens picked after that stays, and STAR TRAILS keeps the lens in
 * use. Both put the focus at infinity (manual), and AF comes back when they go. The camera keeps the focus of each lens over a
 * restart of the app: closed (or updated) on ASTRO, it opened in Photo with the focus still at infinity and nothing gave AF back
 * (Paulo, Dec 29). So which ones were set is kept too.
 */
@Composable
internal fun NightAstroEffect(plan: NightPlan?, state: CaptureUiState, dispatch: CaptureDispatch) {
    val context = LocalContext.current
    remember(context) { NightSettings.init(context) }
    val set = remember { mutableSetOf<String>() }
    val moved = remember { booleanArrayOf(false) }
    val stars = plan == NightPlan.Astro || plan == NightPlan.StarTrails
    val camera = state.capabilities.lenses.firstOrNull { it.id == state.selectedLensId }
        ?.let { it.physicalCameraId.ifBlank { it.cameraId }.ifBlank { it.barGroup } }.orEmpty()
    LaunchedEffect(plan, state.selectedLensId, camera, state.capabilities.manualFocus.supported) {
        val target = if (plan == NightPlan.Astro) astroLens(state.capabilities.lenses) else null
        val move = target != null && !moved[0] && state.selectedLensId != target
        val held = NightSettings.focusHeldOn
        when (nightFocusStep(stars, move, camera.isNotEmpty() && state.capabilities.manualFocus.supported, camera in set, camera in held)) {
            NightFocusStep.ToAstroLens -> dispatch(com.rawr.camera.architecture.SelectLens(target!!))
            NightFocusStep.Infinity -> {
                NightSettings.focusHeldOn = held + camera
                set += camera
                dispatch(com.rawr.camera.architecture.SetFocusMode(FocusMode.Mf))
                dispatch(com.rawr.camera.architecture.SetManualFocus(1f))
            }
            NightFocusStep.BackToAf -> {
                NightSettings.focusHeldOn = held - camera
                dispatch(com.rawr.camera.architecture.SetFocusMode(FocusMode.Af))
            }
            NightFocusStep.None -> Unit
        }
        moved[0] = target != null
        if (!stars) set.clear()
    }
}

/** A Night run: the screen at its lowest brightness until the frames are in. */
@Composable
private fun NightDimEffect(dim: Boolean) {
    val view = LocalView.current
    DisposableEffect(dim) {
        var c = view.context
        while (c is android.content.ContextWrapper && c !is android.app.Activity) c = c.baseContext
        val window = (c as? android.app.Activity)?.window
        val before = window?.attributes?.screenBrightness
        if (dim && window != null) window.attributes = window.attributes.apply { screenBrightness = 0.01f }
        onDispose {
            if (dim && window != null && before != null) window.attributes = window.attributes.apply { screenBrightness = before }
        }
    }
}

/** What a long press on a NIGHT / LONG / DRIVE chip says (English keys, translated in the i18n files). */
internal fun chipHelp(tag: String, label: String): String? = when (tag) {
    "night_plan" -> if (label == "EFFECT")
        "Effect: SMOOTH averages the frames, so moving water, clouds and crowds blur; TRAILS keeps the brightest of each frame, for light trails such as cars (needs the dark). For stars, NIGHT's STAR TRAILS. Tap to change."
        else "How NIGHT takes the shot, always on a tripod. AUTO picks LOW LT or ASTRO from how dark the scene is. LOW LT (low light): dark scenes without stars (a street, a room, a beach), several long frames merged. ASTRO: stars as points on a dark sky. TRAILS (star trails): the stars' arcs over a long run. Tap to change."
    "night_time" -> if (label == "LENGTH")
        "Length: how long the exposure lasts; longer gives more blur on what moves. Tap to change."
        else "Time: how long NIGHT gathers light. AUTO picks it from the light; longer is cleaner but needs a steadier phone; ∞ runs until you tap the shutter. Tap to change."
    "night_shot" -> "Shot: the frames and shutter the shot will take, with its ISO and total time. It follows the light."
    "night_steady" -> "Steady: whether the phone is still enough. TRIPOD NEEDED: rest it on something. HANDHELD: short frames, aligned on the phone."
    "night_frame", "burst_frame", "bracket_frame" -> "Frame: how far the shot is. Tap the shutter to stop early; the frames already taken are kept."
    "night_left" -> "Left: the time until the shot is done."
    "night_elapsed" -> "Elapsed: the time since the run started. The trails so far show on the picture; tap the shutter to stop and save them."
    "bracket_frames" -> "Frames: how many photos the set takes. Tap to change."
    "bracket_step" -> "Step: the exposure between one photo and the next. Tap to change."
    "bracket_centre" -> "Centre: moves the whole set darker (−) or brighter (+) from the meter, without touching EV. Tap to change."
    "bracket_hdr" -> "HDR: what the set is merged into after it. JPG: one photo, with what moved left out. DNG: one linear raw with the whole range, for Lightroom. BOTH, or OFF for the photos alone. Tap to change."
    "burst_frames" -> "Frames: how many RAW frames a tap takes. Tap to change."
    "interval_frames" -> "Frames: how many RAW frames INTERVAL takes, up to 600, or ∞ until you tap the shutter again. It also stops by itself with less than 1 GB free (about 6 MB a frame at 1x). Tap to change."
    "burst_fps" -> "FPS: frames a second. The camera runs 30; 15 keeps 1 in 2, 10 keeps 1 in 3. Tap to change."
    "burst_every" -> "Every: the seconds between frames in INTERVAL. Tap to change."
    "burst_info" -> "RAW: how long the burst lasts; its frames go into one .rraw file."
    "burst_viewer" -> "Bursts: opens the burst viewer, to save frames as DNG or stack them."
    "burst_stop", "bracket_stop" -> "Tap the shutter to stop early."
    "combine_kind" -> "DOUBLE lays two photos over each other, as film exposed twice; DIPTYCH puts the middle half of " +
        "each side by side, as a half-frame camera. Both are made from the RAW. Change it with DRIVE."
    "combine_photo" -> "Which photo of the two the shutter takes next. Each is also saved on its own; the combined one " +
        "is saved after the second."
    "combine_cancel" -> "Gives up this set after its first photo (that photo stays)."
    "combine_info" -> "DOUBLE: the two photos' RAW averaged, highlights kept white. DIPTYCH: two half frames side by side."
    else -> null
}

/** BRACKET's RANGE as a ruler: the set's EVs (darkest first), the held one, the title and what goes under it. */
internal data class RangeRuler(
    val evs: List<Double>,
    val selected: Int?,
    val title: String,
    val caption: String?,
    val ends: Pair<String?, String?>
)

@Composable
private fun RangeRulerContent(ruler: RangeRuler, o: com.rawr.camera.model.Orientation) {
    val accent = DockLayout.AccentText
    val held = ruler.selected != null
    Column(Modifier.uprightInLandscape(o).fillMaxWidth().padding(horizontal = 6.dp),
        horizontalAlignment = Alignment.CenterHorizontally) {
        // Tight line heights: with the phone's larger text sizes the EVs under the ruler fell out of the 48 dp chip
        // (Paulo, Dec 13: they didn't show).
        Text(tr(ruler.title), color = if (held) accent else DockLayout.Label, fontFamily = CaptureMono,
            fontWeight = FontWeight.SemiBold, fontSize = 7.5.sp, lineHeight = 8.5.sp, maxLines = 1, softWrap = false,
            modifier = Modifier.marqueeIfLong())
        val n = ruler.evs.size.coerceAtLeast(1)
        val zero = ruler.evs.indexOfFirst { kotlin.math.abs(it) < 1e-6 }
        androidx.compose.foundation.Canvas(Modifier.fillMaxWidth().height(13.dp)) {
            // A tick at the middle of each photo's share of the chip (where a finger picks it).
            val y = size.height / 2f
            val xs = List(n) { (it + 0.5f) / n * size.width }
            drawLine(Color.White.copy(alpha = .28f), androidx.compose.ui.geometry.Offset(xs.first(), y),
                androidx.compose.ui.geometry.Offset(xs.last(), y), 1.5.dp.toPx())
            xs.forEachIndexed { i, x ->
                if (i == ruler.selected) drawCircle(accent, 4.5.dp.toPx(), androidx.compose.ui.geometry.Offset(x, y))
                else {
                    val h = (if (i == zero) 6.dp else 4.dp).toPx()
                    drawLine(Color.White.copy(alpha = .85f), androidx.compose.ui.geometry.Offset(x, y - h),
                        androidx.compose.ui.geometry.Offset(x, y + h), 1.5.dp.toPx())
                }
            }
        }
        if (ruler.caption != null) {
            Text(ruler.caption, color = Color.White, fontFamily = CaptureMono, fontWeight = FontWeight.SemiBold,
                fontSize = 8.5.sp, lineHeight = 9.5.sp, maxLines = 1, softWrap = false)
        } else androidx.compose.foundation.layout.Box(Modifier.fillMaxWidth()) {
            // The ends' EVs under the end ticks, and 0 under the middle when the set is centred.
            val small = androidx.compose.ui.text.TextStyle(fontFamily = CaptureMono, fontSize = 8.sp, lineHeight = 9.sp)
            Text(ruler.ends.first ?: "", color = DockLayout.Label, style = small, maxLines = 1,
                modifier = Modifier.align(Alignment.CenterStart))
            if (n % 2 == 1 && zero == n / 2) Text("0", color = DockLayout.Label, style = small, maxLines = 1,
                modifier = Modifier.align(Alignment.Center))
            Text(ruler.ends.second ?: "", color = DockLayout.Label, style = small, maxLines = 1,
                modifier = Modifier.align(Alignment.CenterEnd))
        }
    }
}

/** What a double tap on a chip resets (null: nothing to reset). */
private fun chipReset(tag: String): (() -> Unit)? = when (tag) {
    "night_plan" -> { { NightSettings.resetPlan() } }
    "night_time" -> { { NightSettings.resetTime() } }
    "bracket_frames", "bracket_step", "bracket_centre", "bracket_hdr", "burst_frames", "burst_fps", "burst_every", "interval_frames" ->
        { { com.rawr.camera.burst.BurstDrive.resetChip(tag) } }
    else -> null
}

/**
 * NIGHT STAR TRAILS (from apos-fandango's Rawr X14U, his live build-up): the trails so far over the picture, after each
 * frame, until the run ends. The combine's image is the sensor's way up; it is turned to stand as the viewfinder does.
 */
@Composable
internal fun NightTrailsLayer(modifier: Modifier = Modifier) {
    val trails by NightRun.trails.collectAsState()
    val t = trails ?: return
    val argb = t.argb ?: return
    if (t.width <= 0 || t.height <= 0 || argb.size < t.width * t.height) return
    val image = remember(t.version, t.width, t.height) {
        runCatching {
            var bmp = android.graphics.Bitmap.createBitmap(argb, t.width, t.height, android.graphics.Bitmap.Config.ARGB_8888)
            if (bmp.width > bmp.height) bmp = android.graphics.Bitmap.createBitmap(bmp, 0, 0, bmp.width, bmp.height,
                android.graphics.Matrix().apply { postRotate(90f) }, true)
            bmp.asImageBitmap()
        }.getOrNull()
    } ?: return
    androidx.compose.foundation.Image(image, contentDescription = null, modifier = modifier,
        contentScale = androidx.compose.ui.layout.ContentScale.Fit)
}
