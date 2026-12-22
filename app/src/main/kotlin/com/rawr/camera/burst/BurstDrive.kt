package com.rawr.camera.burst

import android.content.Context
import android.content.SharedPreferences
import com.rawr.camera.integration.RawPreviewCoordinator
import com.rawr.camera.video.RawVideoRecorder
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow

/**
 * Rawr 17U fork: Photo's DRIVE key, SINGLE or BURST (Paulo, Dec 13: a tap takes the set number of frames, no holding;
 * bursts longer than 100 frames wanted). A burst is a short RAW recording: the camera's RAW frames, losslessly
 * compressed, streamed into one .rraw (video/RawVideoWriter, the RAW video's writer: it held 212 MB/s for minutes on
 * the 17U, where a DNG per frame at 12 MP would need ~250 MB/s at 10 fps), in Documents/Rawr RAW beside the RAW
 * videos; Settings > Video's CinemaDNG conversion turns it into one DNG per frame. A tap starts FRAMES frames at FPS;
 * a second tap stops early (the frames in are kept).
 */
object BurstDrive {
    val FRAMES = listOf(10, 20, 30, 60, 100, 200, 300)
    /** The camera runs 30 fps: 1 frame in 3, in 2, every frame. */
    val SPEEDS = listOf(10, 15, 30)
    private const val CAMERA_FPS = 30

    data class Run(val total: Int, val kept: Int = 0, val stopping: Boolean = false, val startedAtMs: Long = 0L)

    /** INTERVAL: seconds between photos. */
    val INTERVALS = listOf(1, 2, 5, 10, 30, 60)
    /**
     * INTERVAL's photo counts: BURST's and 600, and 0 = until stopped (Paulo, Dec 14, after apos-fandango's TIMED BURST
     * with 600 and ∞). A run stops at the shutter, or by itself when less than [MIN_FREE_BYTES] are free.
     */
    val INTERVAL_FRAMES = FRAMES + listOf(600, 0)
    /** Below this free space a burst or interval stops by itself, its frames kept. */
    const val MIN_FREE_BYTES = 1L shl 30
    /** The native writer's cap for a run until stopped (about 3.8 days at 1 s). */
    private const val UNTIL_STOPPED_FRAMES = 1_000_000

    /** A count as the chips show it: "∞" for until stopped. */
    fun framesLabel(n: Int): String = if (n <= 0) "∞" else "$n"

    /** BRACKET: photos in a set, and the step between them in thirds of a stop (1/3 to 3 EV). */
    val BRACKET_FRAMES = listOf(3, 5, 7, 9)
    val BRACKET_STEPS = listOf(1, 2, 3, 6, 9)
    private val bracketOnFlow = MutableStateFlow(false)
    private val bracketFramesFlow = MutableStateFlow(3)
    private val bracketStepFlow = MutableStateFlow(3)
    /**
     * CENTRE: the set moved off the meter, in thirds of a stop (Oleg Seknin on Telegram, Dec 13: more frames under or
     * over the meter without reaching for EV); HDR: the in-camera merge on or off (he merges the DNGs elsewhere).
     */
    val BRACKET_SHIFTS = listOf(0, 3, 6, 9, -9, -6, -3)
    private val bracketShiftFlow = MutableStateFlow(0)
    /** HDR: what the set is merged into after it: OFF, JPG (exposure fusion), DNG (one linear DNG), BOTH. */
    val HDR_MODES = listOf("OFF", "JPG", "DNG", "BOTH")
    private val bracketHdrModeFlow = MutableStateFlow(1)
    private val combineKindFlow = MutableStateFlow(0)
    /** Rawr 17U fork: DRIVE is DOUBLE (1) or DIPTYCH (2), with [on]; 0 = neither (CombineDrive). */
    val combineKind: StateFlow<Int> = combineKindFlow.asStateFlow()
    val bracketShiftThirds: StateFlow<Int> = bracketShiftFlow.asStateFlow()
    val bracketHdrMode: StateFlow<Int> = bracketHdrModeFlow.asStateFlow()
    /**
     * DRIVE is BRACKET (with [on]): a set of ordinary photos around the metered exposure, one per press (the idea and
     * the frame / step choices from apos-fandango's rawr-xiaomi14u; taken by the capture screen's controller).
     */
    val bracketOn: StateFlow<Boolean> = bracketOnFlow.asStateFlow()
    val bracketFrames: StateFlow<Int> = bracketFramesFlow.asStateFlow()
    val bracketStepThirds: StateFlow<Int> = bracketStepFlow.asStateFlow()
    /** A bracket set is being taken: its photos are single frames (StillCaptureCoordinator). */
    @Volatile var bracketShooting = false
        private set

    /** Each photo's offset from the meter in EV, darkest first, centred on the meter moved by CENTRE. */
    fun bracketEvs(): List<Double> {
        val n = bracketFramesFlow.value
        val step = bracketStepFlow.value / 3.0
        val shift = bracketShiftFlow.value / 3.0
        return List(n) { (it - (n - 1) / 2.0) * step + shift }
    }

    /** CENTRE's value: "0 EV", "+1 EV", "−2 EV". */
    fun shiftLabel(thirds: Int): String = when {
        thirds == 0 -> "0 EV"
        thirds > 0 -> "+${thirds / 3} EV"
        else -> "−${-thirds / 3} EV"
    }

    /** The set's darkest and brightest offsets, as RANGE shows them: "±2 EV" when centred, "−3…+1 EV" moved. */
    fun rangeLabel(): String {
        val evs = bracketEvs()
        fun ev(v: Double): String {
            val t = "%.1f".format(java.util.Locale.ROOT, kotlin.math.abs(v)).removeSuffix(".0")
            return if (v > 0) "+$t" else if (v < 0) "−$t" else "0"
        }
        return if (bracketShiftFlow.value == 0) "±" + ev(evs.last()).removePrefix("+") + " EV"
        else ev(evs.first()) + "…" + ev(evs.last()) + " EV"
    }

    /** A double tap on a BURST / INTERVAL / BRACKET chip: back to its first value (as the other keys do). */
    fun resetChip(tag: String) {
        if (runFlow.value != null) return
        val e = prefs?.edit()
        when (tag) {
            "bracket_frames" -> { bracketFramesFlow.value = 3; e?.putInt("bracket_frames", 3) }
            "bracket_step" -> { bracketStepFlow.value = 3; e?.putInt("bracket_step", 3) }
            "bracket_centre" -> { bracketShiftFlow.value = 0; e?.putInt("bracket_shift", 0) }
            "bracket_hdr" -> { bracketHdrModeFlow.value = 1; e?.putInt("bracket_hdr_mode", 1) }
            "burst_frames" -> { framesFlow.value = 30; e?.putInt("frames", 30) }
            "burst_fps" -> { fpsFlow.value = 10; e?.putInt("fps", 10) }
            "burst_every" -> { intervalFlow.value = 2; e?.putInt("interval", 2) }
            "interval_frames" -> { intervalFramesFlow.value = 60; e?.putInt("interval_frames", 60) }
            else -> return
        }
        e?.apply()
    }

    // Rawr 17U fork (Dec 19): each row value picked from its list (the row's keys open them, Choices.kt).
    private fun pick(flow: MutableStateFlow<Int>, key: String, value: Int) {
        if (runFlow.value != null) return
        flow.value = value
        prefs?.edit()?.putInt(key, value)?.apply()
    }
    fun setFrames(v: Int) = pick(framesFlow, "frames", v)
    fun setFps(v: Int) = pick(fpsFlow, "fps", v)
    fun setInterval(v: Int) = pick(intervalFlow, "interval", v)
    fun setIntervalFrames(v: Int) = pick(intervalFramesFlow, "interval_frames", v)
    fun setBracketFrames(v: Int) = pick(bracketFramesFlow, "bracket_frames", v)
    fun setBracketStep(v: Int) = pick(bracketStepFlow, "bracket_step", v)
    fun setBracketShift(v: Int) = pick(bracketShiftFlow, "bracket_shift", v)
    fun setBracketHdr(i: Int) { pick(bracketHdrModeFlow, "bracket_hdr_mode", i); lastFlow.value = "" }

    fun cycleBracketShift() {
        if (runFlow.value != null) return
        val next = BRACKET_SHIFTS[(BRACKET_SHIFTS.indexOf(bracketShiftFlow.value).coerceAtLeast(0) + 1) % BRACKET_SHIFTS.size]
        bracketShiftFlow.value = next
        prefs?.edit()?.putInt("bracket_shift", next)?.apply()
    }

    fun cycleBracketHdr() {
        if (runFlow.value != null) return
        bracketHdrModeFlow.value = (bracketHdrModeFlow.value + 1) % HDR_MODES.size
        lastFlow.value = ""
        prefs?.edit()?.putInt("bracket_hdr_mode", bracketHdrModeFlow.value)?.apply()
    }

    /** "⅓", "⅔", "1", "2", "3" for a step in thirds. */
    fun stepLabel(thirds: Int): String = when (thirds) { 1 -> "⅓"; 2 -> "⅔"; else -> "${thirds / 3}" }

    fun cycleBracketFrames() {
        if (runFlow.value != null) return
        val next = BRACKET_FRAMES[(BRACKET_FRAMES.indexOf(bracketFramesFlow.value).coerceAtLeast(0) + 1) % BRACKET_FRAMES.size]
        bracketFramesFlow.value = next
        prefs?.edit()?.putInt("bracket_frames", next)?.apply()
    }

    fun cycleBracketStep() {
        if (runFlow.value != null) return
        val next = BRACKET_STEPS[(BRACKET_STEPS.indexOf(bracketStepFlow.value).coerceAtLeast(0) + 1) % BRACKET_STEPS.size]
        bracketStepFlow.value = next
        prefs?.edit()?.putInt("bracket_step", next)?.apply()
    }

    /** The shutter with DRIVE on BRACKET, DOUBLE or DIPTYCH goes to the controller (null otherwise: [press] takes it). */
    fun shutterAction(): com.rawr.camera.architecture.CaptureAction? =
        if (onFlow.value && bracketOnFlow.value) com.rawr.camera.architecture.StartBracket(bracketEvs())
        else if (onFlow.value && combineKindFlow.value != 0) com.rawr.camera.architecture.PressCombine(combineKindFlow.value)
        else null

    fun bracketStarted(total: Int) {
        bracketShooting = true
        runFlow.value = Run(total, startedAtMs = android.os.SystemClock.uptimeMillis())
    }
    fun bracketProgress(taken: Int) { runFlow.value = runFlow.value?.copy(kept = taken) }
    fun bracketStop() { runFlow.value = runFlow.value?.copy(stopping = true) }
    /** The HDR merge's progress / result in the BRACKET row's last chip. */
    fun bracketHdr(result: String) { lastFlow.value = result }

    fun hdrMerge(tag: String, count: Int, startedAtMillis: Long, evs: List<Double>, jpeg: Boolean, dng: Boolean): String =
        context?.let { BracketHdr.mergeSet(it, tag, count, startedAtMillis, evs, jpeg, dng) } ?: "no context"

    fun bracketFinished(result: String) {
        bracketShooting = false
        lastFlow.value = result
        runFlow.value = null
    }

    private var prefs: SharedPreferences? = null
    private val intervalOnFlow = MutableStateFlow(false)
    private val intervalFlow = MutableStateFlow(2)
    /** DRIVE is INTERVAL (with [on]): one photo every [intervalS] seconds, FRAMES of them, into one .rraw. */
    val intervalOn: StateFlow<Boolean> = intervalOnFlow.asStateFlow()
    val intervalS: StateFlow<Int> = intervalFlow.asStateFlow()
    private val intervalFramesFlow = MutableStateFlow(60)
    /** INTERVAL's photo count (its own, from [INTERVAL_FRAMES]; 0 = until stopped). */
    val intervalFrames: StateFlow<Int> = intervalFramesFlow.asStateFlow()
    private val onFlow = MutableStateFlow(false)
    private val framesFlow = MutableStateFlow(30)
    private val fpsFlow = MutableStateFlow(10)
    private val runFlow = MutableStateFlow<Run?>(null)
    private val lastFlow = MutableStateFlow("")
    /** DRIVE is BURST (kept across launches). */
    val on: StateFlow<Boolean> = onFlow.asStateFlow()
    val frames: StateFlow<Int> = framesFlow.asStateFlow()
    val fps: StateFlow<Int> = fpsFlow.asStateFlow()
    val run: StateFlow<Run?> = runFlow.asStateFlow()
    /** The last burst's result as the panel shows it ("30 frames · 0 lost"), or its failure. */
    val last: StateFlow<String> = lastFlow.asStateFlow()

    @Volatile private var context: Context? = null
    @Volatile private var preview: RawPreviewCoordinator? = null

    fun attach(context: Context, preview: RawPreviewCoordinator) {
        this.context = context.applicationContext
        this.preview = preview
        if (prefs != null) return
        val p = context.applicationContext.getSharedPreferences("rawr_burst", Context.MODE_PRIVATE)
        prefs = p
        onFlow.value = p.getBoolean("on", false)
        framesFlow.value = p.getInt("frames", 30).takeIf { it in FRAMES } ?: 30
        fpsFlow.value = p.getInt("fps", 10).takeIf { it in SPEEDS } ?: 10
        intervalOnFlow.value = p.getBoolean("interval_on", false) && onFlow.value
        intervalFlow.value = p.getInt("interval", 2).takeIf { it in INTERVALS } ?: 2
        // Before INTERVAL had its own count it used BURST's: start from that.
        intervalFramesFlow.value = p.getInt("interval_frames", framesFlow.value).takeIf { it in INTERVAL_FRAMES } ?: 60
        bracketOnFlow.value = p.getBoolean("bracket_on", false) && onFlow.value && !intervalOnFlow.value
        bracketFramesFlow.value = p.getInt("bracket_frames", 3).takeIf { it in BRACKET_FRAMES } ?: 3
        bracketStepFlow.value = p.getInt("bracket_step", 3).takeIf { it in BRACKET_STEPS } ?: 3
        bracketShiftFlow.value = p.getInt("bracket_shift", 0).takeIf { it in BRACKET_SHIFTS } ?: 0
        bracketHdrModeFlow.value = p.getInt("bracket_hdr_mode", 1).takeIf { it in HDR_MODES.indices } ?: 1
        combineKindFlow.value = p.getInt("combine_kind", 0).takeIf { it in 0..2 && onFlow.value && !intervalOnFlow.value &&
            !bracketOnFlow.value } ?: 0
    }

    /** DRIVE: SINGLE, BURST, INTERVAL, BRACKET, DOUBLE, DIPTYCH, and round again. */
    fun toggle() {
        if (runFlow.value != null || CombineDrive.run.value != null) return
        when {
            !onFlow.value -> { onFlow.value = true; intervalOnFlow.value = false; bracketOnFlow.value = false; combineKindFlow.value = 0 }
            // Rawr 17U fork: after BRACKET, DOUBLE then DIPTYCH (CombineDrive), then SINGLE again.
            bracketOnFlow.value -> { bracketOnFlow.value = false; combineKindFlow.value = 1 }
            combineKindFlow.value == 1 -> combineKindFlow.value = 2
            combineKindFlow.value == 2 -> { onFlow.value = false; intervalOnFlow.value = false; combineKindFlow.value = 0 }
            intervalOnFlow.value -> { intervalOnFlow.value = false; bracketOnFlow.value = true }
            else -> intervalOnFlow.value = true
        }
        lastFlow.value = ""
        prefs?.edit()?.putBoolean("on", onFlow.value)?.putBoolean("interval_on", intervalOnFlow.value)
            ?.putBoolean("bracket_on", bracketOnFlow.value)?.putInt("combine_kind", combineKindFlow.value)?.apply()
    }

    /** DRIVE's choices, as the tray shows them (Rawr 17U fork, Dec 19: picked from a tray, not cycled by taps). */
    val MODES = listOf("SINGLE", "BURST", "INTERVAL", "BRACKET", "DOUBLE", "DIPTYCH")

    /** The current choice, one of [MODES]. */
    fun mode(): String = when {
        !onFlow.value -> "SINGLE"
        combineKindFlow.value == CombineDrive.DOUBLE -> "DOUBLE"
        combineKindFlow.value == CombineDrive.DIPTYCH -> "DIPTYCH"
        bracketOnFlow.value -> "BRACKET"
        intervalOnFlow.value -> "INTERVAL"
        else -> "BURST"
    }

    /** Picks one of [MODES] (not while a burst, a bracket set or a DOUBLE / DIPTYCH set is under way). */
    fun select(mode: String) {
        if (runFlow.value != null || CombineDrive.run.value != null) return
        onFlow.value = mode != "SINGLE"
        intervalOnFlow.value = mode == "INTERVAL"
        bracketOnFlow.value = mode == "BRACKET"
        combineKindFlow.value = when (mode) { "DOUBLE" -> CombineDrive.DOUBLE; "DIPTYCH" -> CombineDrive.DIPTYCH; else -> 0 }
        lastFlow.value = ""
        prefs?.edit()?.putBoolean("on", onFlow.value)?.putBoolean("interval_on", intervalOnFlow.value)
            ?.putBoolean("bracket_on", bracketOnFlow.value)?.putInt("combine_kind", combineKindFlow.value)?.apply()
    }

    fun cycleInterval() {
        if (runFlow.value != null) return
        val next = INTERVALS[(INTERVALS.indexOf(intervalFlow.value).coerceAtLeast(0) + 1) % INTERVALS.size]
        intervalFlow.value = next
        prefs?.edit()?.putInt("interval", next)?.apply()
    }

    fun cycleFrames() {
        if (runFlow.value != null) return
        val next = FRAMES[(FRAMES.indexOf(framesFlow.value).coerceAtLeast(0) + 1) % FRAMES.size]
        framesFlow.value = next
        prefs?.edit()?.putInt("frames", next)?.apply()
    }

    fun cycleIntervalFrames() {
        if (runFlow.value != null) return
        val next = INTERVAL_FRAMES[(INTERVAL_FRAMES.indexOf(intervalFramesFlow.value).coerceAtLeast(0) + 1) %
            INTERVAL_FRAMES.size]
        intervalFramesFlow.value = next
        prefs?.edit()?.putInt("interval_frames", next)?.apply()
    }

    /** Bytes free where the .rraw files go (Documents, on the shared storage). */
    private fun freeBytes(): Long = runCatching {
        android.os.StatFs(android.os.Environment.getExternalStorageDirectory().path).availableBytes
    }.getOrDefault(Long.MAX_VALUE)

    fun cycleFps() {
        if (runFlow.value != null) return
        val next = SPEEDS[(SPEEDS.indexOf(fpsFlow.value).coerceAtLeast(0) + 1) % SPEEDS.size]
        fpsFlow.value = next
        prefs?.edit()?.putInt("fps", next)?.apply()
    }

    /** The shutter with DRIVE on BURST: start a burst, or stop the one running (its frames are kept). */
    @Synchronized fun press() {
        if (bracketOnFlow.value) return  // BRACKET goes through [shutterAction]
        val running = runFlow.value
        if (running != null) {
            runFlow.value = running.copy(stopping = true)
            return
        }
        val context = context ?: return
        val preview = preview ?: return
        val fps = fpsFlow.value
        // INTERVAL: one camera frame in 30 x seconds.
        val interval = if (intervalOnFlow.value) intervalFlow.value else 0
        // 0 = until stopped (INTERVAL only): the run's total reads 0 (the chips show ∞).
        val total = if (interval > 0) intervalFramesFlow.value else framesFlow.value
        val untilStopped = total <= 0
        val every = if (interval > 0) CAMERA_FPS * interval else CAMERA_FPS / fps
        if (freeBytes() < MIN_FREE_BYTES) {
            lastFlow.value = "storage full"
            return
        }
        runFlow.value = Run(total, startedAtMs = android.os.SystemClock.uptimeMillis())
        Thread({
            val recorder = RawVideoRecorder(context, preview)
            var result = ""
            var storageLow = false
            try {
                recorder.start(CAMERA_FPS, preview.captureDeviceRotationDegrees, "Burst", "Native", startTone = false,
                    burstFrames = if (untilStopped) UNTIL_STOPPED_FRAMES else total, burstEvery = every,
                    burstIntervalMs = interval * 1000)
                val limitMs = if (untilStopped) Long.MAX_VALUE else total * 1000L * every / CAMERA_FPS + 6_000L
                val started = android.os.SystemClock.uptimeMillis()
                var spaceCheckAt = started
                while (true) {
                    Thread.sleep(40)
                    val kept = recorder.stats().optInt("burstKept")
                    val now = runFlow.value ?: break
                    runFlow.value = now.copy(kept = kept)
                    val nowMs = android.os.SystemClock.uptimeMillis()
                    // Long runs (600 frames are ~3.6 GB at 1x, until stopped has no end): stop with 1 GB left.
                    if (nowMs - spaceCheckAt >= 2_000L) {
                        spaceCheckAt = nowMs
                        if (freeBytes() < MIN_FREE_BYTES) {
                            storageLow = true
                            break
                        }
                    }
                    val done = if (untilStopped) kept >= UNTIL_STOPPED_FRAMES else kept >= total
                    if (done || now.stopping || nowMs - started > limitMs) break
                }
                val stats = recorder.stats()
                recorder.close()
                val kept = stats.optInt("burstKept")
                val lost = stats.optInt("dropped")
                result = "$kept frames" + (if (lost > 0) " · $lost lost" else "") + if (storageLow) " · storage full" else ""
                android.util.Log.i("RawrBurst", "BURST_DONE asked=$total storageLow=$storageLow fps=$fps intervalS=$interval kept=$kept dropped=$lost " +
                    "cameraMissed=${stats.optInt("cameraMissed")} fileMB=${stats.optDouble("fileMB")} " +
                    "MBps=${stats.optDouble("MBps")} writeMBpsMin1s=${stats.optDouble("writeMBpsMin1s")} " +
                    "ms=${android.os.SystemClock.uptimeMillis() - started}")
            } catch (e: Throwable) {
                runCatching { recorder.close() }
                result = "failed"
                android.util.Log.e("RawrBurst", "BURST_FAILED ${e.message}", e)
            } finally {
                lastFlow.value = result
                runFlow.value = null
            }
        }, "rawr-burst").start()
    }
}
