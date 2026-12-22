package com.rawr.camera.lofic

import android.content.ContentValues
import android.content.Context
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraManager
import android.hardware.camera2.params.ColorSpaceTransform
import android.os.Build
import android.os.Environment
import android.provider.MediaStore
import android.util.Log
import android.util.Rational
import com.rawr.camera.BuildConfig
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.Executors
import kotlin.math.log2

/**
 * Photos of the "1x LOFIC" lens (L2): takes the next Long/Short pair from the running viewfinder session, merges it
 * with the measured k into a float16 DNG (DCIM/Camera, RAWR_..._LOFIC.dng) and hands it to the Renderer for the JPEG.
 * The merge, noise model and DNG writer are the LOFIC screen's. From Anton Tretiakov's (@designation_zero) X17U
 * LOFIC RAW v1.0 spec; needs his root module.
 */
internal object LoficSaver {
    private const val TAG = "RawrLofic"
    private const val CAMERA_ID = "2"
    private val worker = Executors.newSingleThreadExecutor { Thread(it, "lofic-photo") }
    @Volatile private var busy = false

    /** True when the shutter belongs to a LOFIC session; the photo is then taken here. */
    fun handles(): Boolean = try { LoficNative.active() } catch (e: Throwable) { false }

    /**
     * Rawr 17U fork: TIFF orientation of a LOFIC DNG from the sensor's mount and the phone's posture (clockwise
     * display-rotation degrees, as the app's DNGs use: geometry/OrientationTransform.h presentationQuarterTurns).
     * The orientation used to come from the sensor alone, so a landscape photo was saved as portrait.
     */
    fun tiffOrientation(sensorDegrees: Int, deviceRotationDegrees: Int): Int =
        when (((sensorDegrees - deviceRotationDegrees) % 360 + 360) % 360 / 90) {
            1 -> 6
            2 -> 3
            3 -> 8
            else -> 1
        }

    /** The phone's posture when the shutter was pressed (clockwise display-rotation degrees). */
    @Volatile private var deviceRotationDegrees = 0

    fun capture(context: Context, autoExposure: Boolean, deviceRotationDegrees: Int, tone: LoficToneSettings,
                onDone: (String) -> Unit = {}) {
        if (busy) {
            onDone("LOFIC: still saving the previous photo")
            return
        }
        busy = true
        this.deviceRotationDegrees = deviceRotationDegrees
        val app = context.applicationContext
        // Multi-frame: the frames after the first one taken are kept, so the burst is consecutive frames.
        val frames = frameCount()
        val releaseLut = tone.pinLut()
        worker.execute {
            try {
                val shot = try {
                    LoficNative.follow(if (frames > 1) frames else 0)
                    LoficNative.request()
                    val intent = LoficExposureIntent.decode(LoficNative.exposureIntent())
                    val enabled = (property("debug.rawr.lofic_ae") ?: 1.0) != 0.0
                    when {
                        intent == null -> fixedExposure(app, frames, matchViewfinder = autoExposure)
                        intent.shouldSolve(enabled) -> optimalExposure(app, frames, intent)
                        else -> fixedExposure(app, frames, intent.mode != LoficExposureIntent.MANUAL, intent)
                    }
                } finally {
                    // Stop copying RAWs and resume AE before alignment, DNG writing or storage I/O.
                    LoficNative.follow(0)
                }
                onDone(save(app, shot.pair, shot.extraEv, shot.stackReference, tone))
            } catch (e: Throwable) {
                Log.w(TAG, "LOFIC photo", e)
                onDone("LOFIC photo failed: ${e.message}")
            } finally {
                runCatching { LoficNative.stackEnd() }
                releaseLut()
                busy = false
            }
        }
    }

    private fun matrix(t: ColorSpaceTransform?): Array<Rational>? =
        t?.let { m -> Array(9) { i -> m.getElement(i % 3, i / 3) } }

    // The gyro and estimated OIS gain are used only to rank frames and retry a shaky single shot.
    private const val BLUR_PX = 2.0
    private const val OIS_GAIN = 4.0
    private const val STEADY_TRIES = 3
    private const val FOCAL_PX_DEFAULT = 2700.0  // 23 mm equivalent on the 4096 pixel wide frame

    private fun property(name: String): Double? = runCatching {
        val c = Class.forName("android.os.SystemProperties")
        (c.getMethod("get", String::class.java).invoke(null, name) as String).toDoubleOrNull()
    }.getOrNull()

    /** The lens's focal length in pixels of the LOFIC frame (focal length / sensor width x frame width). */
    private fun focalPixels(context: Context): Double = runCatching {
        val c = context.getSystemService(CameraManager::class.java).getCameraCharacteristics(CAMERA_ID)
        val focal = c.get(CameraCharacteristics.LENS_INFO_AVAILABLE_FOCAL_LENGTHS)!![0].toDouble()
        val width = c.get(CameraCharacteristics.SENSOR_INFO_PHYSICAL_SIZE)!!.width.toDouble()
        (focal / width * LoficSetup.RAW_WIDTH).takeIf { it in 1500.0..6000.0 }
    }.getOrNull() ?: FOCAL_PX_DEFAULT

    private fun initialPair(frames: Int): Array<Any>? =
        LoficExposureIntent.initialPair(frames > 1, LoficNative::active, LoficNative::request) {
            LoficNative.waitPair(1500)
        }

    // Only timestamp-confirmed pairs can settle a request or enter the stack.
    private fun matchedPair(): Array<Any>? =
        LoficNative.waitPair(1500)?.takeIf { LoficExposureIntent.hasMatchedExposure(it) }

    // Rawr 17U fork, LOFIC multi-frame (native imaging/LoficStack.h): a photo is FRAMES pairs at one exposure, stacked
    // onto the steadiest of them (the gyroscope over each frame's own exposure). debug.rawr.lofic_frames sets the
    // number for tests (1 = one frame, as before; 8 at most: each frame waits in memory, 50 MB).
    private const val FRAMES = 4

    private fun frameCount(): Int = (property("debug.rawr.lofic_frames")?.toInt() ?: FRAMES).coerceIn(1, 8)

    /** What the shutter took: the pair that carries the photo's data and, with a stack, its index in it (else -1). */
    private class Shot(val pair: Array<Any>?, val extraEv: Double, val stackReference: Int = -1)

    /** The frames of one photo: each goes to the native stack; the steadiest is kept here as the reference. */
    private class Burst(context: Context, private val wanted: Int) {
        private val focal = focalPixels(context)
        // debug.rawr.lofic_dump 1: every pair of the photo to <external files>/lofic_dump (L<n>.bin, S<n>.bin), to
        // tune the stack against real frames.
        private val dump = if ((property("debug.rawr.lofic_dump") ?: 0.0) >= 1.0) {
            runCatching {
                java.io.File(context.getExternalFilesDir(null), "lofic_dump").apply { deleteRecursively(); mkdirs() }
            }.getOrNull()
        } else null
        private var dumped = 0
        private val gain = (property("debug.rawr.lofic_ois_gain") ?: OIS_GAIN).coerceIn(1.0, 16.0)
        private val swings = StringBuilder()
        private val gaps = StringBuilder()
        private var lastStamp = 0L
        private var held = 0
        var best: Array<Any>? = null
            private set
        var bestIndex = -1
            private set
        var bestPx = Double.MAX_VALUE
            private set
        var count = 0
            private set

        /** False only for single-frame selection when gyro is unavailable (multi-frame stacks still need all frames). */
        fun add(pair: Array<Any>): Boolean {
            val stamp = (pair[3] as LongArray)[0]
            val exposure = (pair[3] as LongArray)[1]
            val swing = LoficMotion.swing(stamp, stamp + exposure)
            val px = swing?.let { it * focal / gain }
            dump?.let { dir ->
                runCatching {
                    java.io.File(dir, "L$dumped.bin").writeBytes(pair[0] as ByteArray)
                    java.io.File(dir, "S$dumped.bin").writeBytes(pair[1] as ByteArray)
                    Log.i(TAG, "LOFIC_DUMP $dumped long=${(pair[0] as ByteArray).size} short=${(pair[1] as ByteArray).size} " +
                        "size=${(pair[2] as IntArray).joinToString(",")} times=${(pair[3] as LongArray).joinToString(",")}")
                }
                dumped++
            }
            swings.append(if (px == null) " ?" else " %.1f".format(Locale.ROOT, px))
            if (lastStamp != 0L) gaps.append(" ${(stamp - lastStamp) / 1_000_000}")
            lastStamp = stamp
            if (wanted > 1) {
                if (count == 0) LoficNative.stackBegin((pair[2] as IntArray)[0], (pair[2] as IntArray)[1])
                val now = LoficNative.stackAdd(pair[0] as ByteArray, pair[1] as ByteArray)
                if (now <= held) return true  // not taken (size, memory): keep collecting remaining frames
                held = now
            }
            if (best == null || (px != null && px < bestPx)) {
                best = pair
                bestIndex = if (wanted > 1) held - 1 else 0
                if (px != null) bestPx = px
            }
            count++
            return LoficExposureIntent.shouldContinueBurst(wanted, swing != null)
        }

        /** The frames after the last one taken are being kept ([LoficNative.follow]). */
        val follows: Boolean get() = wanted > 1

        /** Enough frames: the number asked for, or with one frame the first within BLUR_PX (three at most). */
        fun complete(): Boolean = if (wanted > 1) count >= wanted else bestPx <= BLUR_PX || count >= STEADY_TRIES

        val stacked: Boolean get() = wanted > 1 && held > 1
        fun describe(): String =
            "frames=$count gapMs=[${gaps.toString().trim()}] swingPx=[${swings.toString().trim()}] kept=${if (bestPx < Double.MAX_VALUE) "%.1f".format(Locale.ROOT, bestPx) else "-"}"
        fun shot(extraEv: Double) = Shot(best, extraEv, if (stacked) bestIndex else -1)
    }

    /** More frames like [first], at the exposure the camera already has (Manual, S, I, or Auto that needs no change). */
    private fun moreFrames(burst: Burst, first: Array<Any>, budgetNs: Long,
                           shortestAcceptedShutter: Long = 0L, longestAcceptedShutter: Long = Long.MAX_VALUE) {
        val t = (first[3] as LongArray)[1]
        val iso = (first[2] as IntArray)[2]
        val start = System.nanoTime()
        while (!burst.complete() && System.nanoTime() - start < budgetNs && LoficNative.active()) {
            if (!burst.follows) LoficNative.request()  // else the next frame is already waiting, or on its way
            val pair = matchedPair() ?: continue
            val e = (pair[3] as LongArray)[1]
            val i = (pair[2] as IntArray)[2]
            // The camera's AE may move between frames: only frames at the first one's exposure stack with it.
            if (e !in shortestAcceptedShutter..longestAcceptedShutter || !LoficExposureIntent.close(e, i, t, iso)) continue
            if (!burst.add(pair)) break
        }
    }

    /** Take the camera's current exposure. For Rawr metering, carry the viewfinder's gain into the DNG. */
    private fun fixedExposure(
        context: Context, frames: Int, matchViewfinder: Boolean, intent: LoficExposureIntent? = null
    ): Shot {
        val target = if (matchViewfinder) LoficNative.viewfinderTargetLogExposure() else Double.NaN
        val first = initialPair(frames) ?: return Shot(null, 0.0)
        if (!LoficExposureIntent.hasMatchedExposure(first)) return Shot(first, 0.0)
        val reported = (first[2] as IntArray)[2]
        val iso = intent?.requestIso(reported) ?: reported
        val shutter = (first[3] as LongArray)[1]
        val extraEv = if (target.isFinite() && shutter > 0 && iso > 0) log2(shutter.toDouble() * iso) - target else 0.0
        if (frames <= 1 || (first[2] as IntArray)[1] < LoficSetup.RAW_HEIGHT) return Shot(first, extraEv)
        val burst = Burst(context, frames)
        val start = System.nanoTime()
        if (burst.add(first)) moreFrames(burst, first, 3_000_000_000L)
        Log.i(TAG, "LOFIC_BURST ${burst.describe()} took=${(System.nanoTime() - start) / 1_000_000}ms")
        return burst.shot(extraEv)
    }

    /**
     * Optimal LOFIC exposure for Auto (Short-ETTR up to Slowest Shutter + perceptual/guided ISO), Shutter Priority
     * (user's shutter + perceptual/guided ETTR ISO), and ISO Priority (user's ISO + Short-ETTR shutter).
     * For a metered S exposure beyond the viewfinder's shutter limit, uses the camera's deferred shutter and ISO.
     * When the live viewfinder is already at the optimal pair, takes consecutive frames with zero switch lag.
     * Returns the pair and extraEv relative to what the viewfinder showed so DNG BaselineExposure matches preview.
     */
    private fun optimalExposure(context: Context, frames: Int, intent: LoficExposureIntent): Shot {
        val vfTargetLogE = runCatching { LoficNative.viewfinderTargetLogExposure() }.getOrElse { Double.NaN }
        val first = initialPair(frames) ?: return Shot(null, 0.0)
        if (!LoficExposureIntent.hasMatchedExposure(first)) return Shot(first, 0.0)
        val ints = first[2] as IntArray
        val longs = first[3] as LongArray
        val width = ints[0]
        val rows = ints[1]
        val iso0 = intent.requestIso(ints[2])
        val t0 = longs[1]
        if (rows < LoficSetup.RAW_HEIGHT || iso0 <= 0 || t0 <= 0) return Shot(first, 0.0)
        // Keep the original reference even if the Short has to be metered again.
        val normalShutterNs = intent.referenceShutterNs(t0)

        fun extraEvFor(e: Long, iso: Int): Double =
            if (vfTargetLogE.isFinite() && vfTargetLogE > 0.0) log2(e.toDouble() * iso) - vfTargetLogE
            else log2(e.toDouble() * iso / (t0.toDouble() * iso0))

        val aeMode = when (intent.mode) {
            LoficExposureIntent.SHUTTER -> 1
            LoficExposureIntent.ISO -> 2
            else -> 0
        }
        val tMin = intent.minNs
        // PR #19: the half-second gyro estimate was too conservative in dim handheld tests.
        // It cut 60 ms to 20–30 ms after flicker rounding with over 8 EV of Short headroom.
        val debugLimit = property("debug.rawr.lofic_tmax_ms")?.takeIf { it.isFinite() }
            ?.let { (it.coerceIn(1.0, 250.0) * 1_000_000.0).toLong() }
        val tMax = intent.shutterLimit(debugLimit)
        val shortestAcceptedShutter = intent.shortestAcceptedShutter(normalShutterNs, tMax)
        val tMaxFrom = when {
            aeMode == 1 -> "S"
            tMax < intent.shutterLimit() -> "prop"
            else -> "ae"
        }
        val guided = LoficMerge.guidedEnabled()

        fun solvePair(pair: Array<Any>, pairT: Long, pairIso: Int): LongArray? = runCatching {
            LoficNative.solveExposure(
                pair[0] as ByteArray, pair[1] as ByteArray, width, rows, pairT, pairIso,
                aeMode, intent.lockedShutterNs, intent.lockedIso, tMin, tMax, frames, guided,
                intent.isoMin, intent.isoMax, intent.flickerNs, normalShutterNs,
                intent.maxShutterDropMilliEv, intent.reportedPerRequestPpm
            )
        }.getOrNull()

        val deferredShutterNs = intent.deferredNs
        val solved = if (deferredShutterNs > 0L) null else solvePair(first, t0, iso0)
        var t1: Long
        var iso1: Int
        val headroom: Double
        val capped: Boolean
        val shortClipped: Boolean
        val costNote: String
        if (deferredShutterNs > 0L) {
            t1 = deferredShutterNs.coerceIn(tMin, tMax)
            iso1 = intent.deferredIso
            headroom = Double.NaN
            capped = false
            shortClipped = false
            costNote = "viewfinder"
        } else if (solved != null && solved.size >= 7) {
            t1 = solved[0].coerceIn(tMin, tMax)
            iso1 = solved[1].toInt().coerceIn(intent.isoMin, intent.isoMax)
            headroom = solved[3] / 1000.0
            capped = (solved[6] and 1L) != 0L
            shortClipped = (solved[6] and 2L) != 0L
            costNote = "cost=%.3fdB(base=%.3f)".format(Locale.ROOT, solved[4] / 1000.0, solved[5] / 1000.0)
        } else {
            // No valid solution. Preserve the metered exposure instead of overriding the user's limits.
            return Shot(first, extraEvFor(t0, iso0))
        }

        val line = ("LOFIC_AE mode=$aeMode t0=$t0 iso0=$iso0 headroomEv=%.2f clipped=$shortClipped -> " +
            "t1=$t1 iso1=$iso1 $costNote capped=$capped tMax=$tMax from=$tMaxFrom normalShutterNs=$normalShutterNs " +
            "maxDropEv=%.1f").format(Locale.ROOT, headroom, intent.maxShutterDropMilliEv / 1000.0)
        val start = System.nanoTime()
        val burst = Burst(context, frames)
        fun done(asked: Boolean, e: Long, iso: Int): Shot {
            val extra = extraEvFor(e, iso)
            Log.i(TAG, ("$line took=${(System.nanoTime() - start) / 1_000_000}ms got=$e iso=$iso asked=$asked " +
                "${burst.describe()} extraEv=%.2f").format(Locale.ROOT, extra))
            return burst.shot(extra)
        }
        if (!shortClipped && t0 in shortestAcceptedShutter..tMax && iso0 in intent.isoMin..intent.isoMax &&
            LoficExposureIntent.close(t0, iso0, t1, iso1)) {
            // The actual preview pair is already usable. Keep it and accept only matching followers.
            val extra = extraEvFor(t0, iso0)
            if (burst.add(first) && frames > 1) {
                LoficNative.setCaptureExposure(t0, iso0)
                try {
                    moreFrames(burst, first, 3_000_000_000L, shortestAcceptedShutter, tMax)
                } finally {
                    LoficNative.setCaptureExposure(0, 0)
                }
            }
            Log.i(TAG, ("$line kept ${burst.describe()} took=${(System.nanoTime() - start) / 1_000_000}ms " +
                "extraEv=%.2f").format(Locale.ROOT, extra))
            return burst.shot(extra)
        }
        LoficNative.setCaptureExposure(t1, iso1)
        try {
            var commandStart = System.nanoTime()
            var sequence = intent.CaptureSequence(t1, iso1, shortestAcceptedShutter, tMax, longs[0])
            var retriedClip = false
            var skipped = 0
            val captureBudgetNs = minOf(15_000_000_000L, maxOf(4_000_000_000L, t1 * (frames + 4L)))
            // Drain the follow queue in timestamp order. Re-requesting on every mismatch would
            // discard already queued frames, including the first valid pair after a delayed switch.
            while (System.nanoTime() - start < captureBudgetNs && LoficNative.active()) {
                if (!burst.follows) LoficNative.request()
                val pair = matchedPair() ?: continue
                val times = pair[3] as LongArray
                val info = pair[2] as IntArray
                if (info[0] != width || info[1] != rows) continue
                val e = times[1]
                val iso = intent.captureIso(info[2], times[4])
                val accepted = sequence.accept(times, info[2], System.nanoTime() - commandStart)
                if (burst.count == 0 || !accepted) {
                    Log.i(TAG, "LOFIC_SETTLE ts=${times[0]} serial=${times[2]} capture=${times[5]} " +
                        "request=${times[3]}/${times[4]} target=$t1/$iso1 got=$e/$iso reported=${info[2]} " +
                        "ratioPpm=${intent.reportedPerRequestPpm} accepted=$accepted skipped=$skipped")
                }
                if (!accepted) {
                    skipped++
                    continue
                }
                if (burst.count == 0 && shortClipped && !retriedClip && sequence.requested) {
                    retriedClip = true
                    val refined = solvePair(pair, e, iso)
                    if (refined != null && refined.size >= 7) {
                        val t2 = refined[0].coerceIn(tMin, tMax)
                        val iso2 = refined[1].toInt().coerceIn(intent.isoMin, intent.isoMax)
                        if (kotlin.math.abs(log2(t2.toDouble() / e)) > 0.25 ||
                            kotlin.math.abs(log2(iso2.toDouble() / iso)) > 0.25) {
                            t1 = t2
                            iso1 = iso2
                            LoficNative.setCaptureExposure(t1, iso1)
                            commandStart = System.nanoTime()
                            sequence = intent.CaptureSequence(t1, iso1, shortestAcceptedShutter, tMax, times[0])
                            continue
                        }
                    }
                }
                if (!burst.add(pair) || burst.complete()) break
            }
            if (burst.count > 0) return done(sequence.requested, sequence.acceptedNs, sequence.acceptedIso)
            // An unconfirmed transition frame is never a fallback. The original metering pair
            // has matching RAWs, metadata and a known exposure, even if the new command failed.
            Log.w(TAG, "$line timeout target=$t1/$iso1 skipped=$skipped fallback=preview")
            return Shot(first, extraEvFor(t0, iso0))
        } finally {
            LoficNative.setCaptureExposure(0, 0)
        }
    }

    private fun save(context: Context, pair: Array<Any>?, extraEv: Double, stackReference: Int,
                     tone: LoficToneSettings): String {
        if (pair == null) return "LOFIC: no Long/Short pair from the camera".also {
            Log.w(TAG, "LOFIC_PHOTO_FAILED reason=no_pair")
        }
        val longBytes = pair[0] as ByteArray
        val shortBytes = pair[1] as ByteArray
        val ints = pair[2] as IntArray
        val longs = pair[3] as LongArray
        val neutralValues = pair[4] as FloatArray
        val shadingValues = pair.getOrNull(5) as? FloatArray
        val shadingDims = pair.getOrNull(6) as? IntArray
        val width = ints[0]
        val rows = ints[1]
        val iso = ints[2].takeIf { it > 0 } ?: 100
        val matched = LoficExposureIntent.hasMatchedExposure(ints, longs)
        val exposureNs = longs[1]
        if (rows in 16 until LoficSetup.RAW_HEIGHT) {
            // Without the root module the HAL reads a 16:9 LOFIC mode (2304 rows) with no real Short gain.
            Log.w(TAG, "LOFIC_PHOTO_FAILED reason=module_missing rows=$rows")
            return "LOFIC: the X17U LOFIC RAW module is not active (16:9 readout, $rows rows) - no LOFIC photo"
        }
        if (width != LoficSetup.RAW_WIDTH || rows < 16 ||
            longBytes.size < rows * LoficSetup.LONG_ROW_BYTES || shortBytes.size < rows * LoficSetup.SHORT_ROW_BYTES) {
            Log.w(TAG, "LOFIC_PHOTO_FAILED reason=size width=$width rows=$rows long=${longBytes.size} short=${shortBytes.size}")
            return "LOFIC: unexpected frame size ${width}x$rows"
        }
        val ramp = LoficMerge.ramp(iso)
        try {
            logStats(longBytes, shortBytes, rows, iso, exposureNs)
            logBands(longBytes, shortBytes, rows, iso, exposureNs, ramp)
        } catch (e: Throwable) {
            Log.w(TAG, "LOFIC_STATS failed", e)
        }
        val ratio = LoficMerge.estimateK(longBytes, shortBytes, rows, iso)
        val model = LoficSetup.modelK(iso)
        // Rawr 17U fork: unified native path for both multi-frame stacking and single-frame guided merge.
        val stackStart = System.nanoTime()
        val effectiveRef = if (stackReference >= 0) stackReference else {
            runCatching {
                LoficNative.stackBegin(width, rows)
                LoficNative.stackAdd(longBytes, shortBytes)
            }
            0
        }
        val stackReport = runCatching { LoficNative.stackMerge(effectiveRef, iso, ratio.k.toFloat()) }.getOrNull()
        val stackFrames = if (stackReport != null) LoficNative.stackMeanFrames().coerceAtLeast(1f) else 1f
        if (stackReference >= 0) {
            Log.i(TAG, "LOFIC_STACK ${stackReport ?: "failed: the reference frame alone"} " +
                "ms=${(System.nanoTime() - stackStart) / 1_000_000}")
        }
        val guided = LoficMerge.guidedEnabled()
        val mergeStart = System.nanoTime()
        val mergeReport = if (stackReport != null) {
            runCatching {
                LoficNative.stackPrepare(
                    ratio.k.toFloat(), iso, neutralValues, ramp.lo.toFloat(), ramp.hi.toFloat(), guided
                )
            }.getOrNull()
        } else null
        Log.i(TAG, "LOFIC_MERGE ${mergeReport ?: "fallback_kotlin"} ms=${(System.nanoTime() - mergeStart) / 1_000_000}")
        // Account for the capture exposure relative to the preview when the metadata is confirmed.
        val baseline = log2(ratio.k * LoficMerge.SHORT_RANGE / LoficMerge.LONG_CLIP) - extraEv
        val c = (context.getSystemService(Context.CAMERA_SERVICE) as CameraManager).getCameraCharacteristics(CAMERA_ID)
        val neutral = neutralValues.takeIf { n -> n.all { it > 0f } }
            ?.map { Rational((it * 1_000_000f).toInt(), 1_000_000) }?.toTypedArray()
        val orientation = tiffOrientation(c.get(CameraCharacteristics.SENSOR_ORIENTATION) ?: 90, deviceRotationDegrees)
        val writer = LoficDngWriter(
            width = width,
            height = rows,
            make = Build.MANUFACTURER,
            model = Build.MODEL,
            uniqueModel = "${Build.MANUFACTURER} ${Build.MODEL} / LOFIC 1x / camera $CAMERA_ID",
            software = "Rawr v${BuildConfig.VERSION_NAME} LOFIC",
            orientation = orientation,
            exposureNs = exposureNs,
            iso = iso,
            baselineExposure = baseline,
            colorMatrix1 = matrix(c.get(CameraCharacteristics.SENSOR_COLOR_TRANSFORM1)),
            colorMatrix2 = matrix(c.get(CameraCharacteristics.SENSOR_COLOR_TRANSFORM2)),
            forwardMatrix1 = matrix(c.get(CameraCharacteristics.SENSOR_FORWARD_MATRIX1)),
            forwardMatrix2 = matrix(c.get(CameraCharacteristics.SENSOR_FORWARD_MATRIX2)),
            calibration1 = matrix(c.get(CameraCharacteristics.SENSOR_CALIBRATION_TRANSFORM1)),
            calibration2 = matrix(c.get(CameraCharacteristics.SENSOR_CALIBRATION_TRANSFORM2)),
            illuminant1 = c.get(CameraCharacteristics.SENSOR_REFERENCE_ILLUMINANT1),
            illuminant2 = c.get(CameraCharacteristics.SENSOR_REFERENCE_ILLUMINANT2)?.toInt(),
            asShotNeutral = neutral,
            // The stack averages stackFrames frames per pixel: that much less noise variance.
            noiseProfile = LoficMerge.noiseProfile(ratio.k, iso).map { it / stackFrames }.toDoubleArray(),
            floatSamples = LoficDngFormat.isFloat(context),
            shading = shadingValues?.takeIf { it.isNotEmpty() },
            shadingCols = shadingDims?.getOrNull(0) ?: 0,
            shadingRows = shadingDims?.getOrNull(1) ?: 0
        )
        val name = "RAWR_" + SimpleDateFormat("yyyyMMdd_HHmmss_SSS", Locale.ROOT).format(Date()) + "_LOFIC.dng"
        val resolver = context.contentResolver
        val values = ContentValues().apply {
            put(MediaStore.MediaColumns.DISPLAY_NAME, name)
            put(MediaStore.MediaColumns.MIME_TYPE, "image/x-adobe-dng")
            put(MediaStore.MediaColumns.RELATIVE_PATH, Environment.DIRECTORY_DCIM + "/Camera")
            put(MediaStore.MediaColumns.IS_PENDING, 1)
        }
        val uri = resolver.insert(MediaStore.Images.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY), values)
            ?: error("MediaStore insert failed")
        val l = IntArray(width)
        val sh = IntArray(width)
        val lb = LoficBlack.long()
        val sb = LoficBlack.short()
        val declaredWhite = (resolver.openOutputStream(uri) ?: error("no output stream")).use { raw ->
            val nativeReady = mergeReport != null || stackReport != null
            writer.write(raw) { y, row ->
                val merged = nativeReady &&
                    LoficNative.stackRow(y, ratio.k.toFloat(), ramp.lo.toFloat(), ramp.hi.toFloat(), row)
                if (!merged) {
                    LoficMerge.unpackLong(longBytes, y, l, lb)
                    LoficMerge.unpackShort(shortBytes, y, sh, sb)
                    LoficMerge.mergeRow(l, sh, ratio.k, row, ramp.lo, ramp.hi)
                }
            }
        }
        values.clear()
        values.put(MediaStore.MediaColumns.IS_PENDING, 0)
        resolver.update(uri, values, null, null)
        val jpeg = queueJpeg(context, uri, name, tone)
        val headroom = log2(LoficMerge.SHORT_RANGE * ratio.k / LoficMerge.LONG_CLIP)
        val module = ratio.measured && ratio.k > 0.75 * model && ratio.k < 1.25 * model
        Log.i(TAG, ("LOFIC_PHOTO_SAVED name=$name rows=$rows k=%.1f measured=${ratio.measured} samples=${ratio.samples} " +
            "model=%.1f iso=$iso exposureNs=$exposureNs headroom=%.2f aeExtraEv=${"%.2f".format(Locale.ROOT, extraEv)} module=$module result=${if (matched) "matched" else "unconfirmed"} " +
            "frames=${"%.2f".format(Locale.ROOT, stackFrames)} white=$declaredWhite jpeg=$jpeg neutral=${neutralValues.joinToString(",") { "%.3f".format(Locale.ROOT, it) }}")
            .format(Locale.ROOT, ratio.k, model, headroom))
        // Rawr 17U fork: per-channel black measurement (lens covered: the Long's real black per channel) and the
        // blacks in use, for the black calibration.
        Log.i(TAG, "LOFIC_BLACK name=$name iso=$iso darkLong=${LoficBlack.darkMeans(longBytes, rows)} " +
            "useLong=${LoficBlack.long().joinToString(",")} useShort=${LoficBlack.short().joinToString(",")}")
        return "LOFIC: saved $name (%.1f stops above the Long clip). ".format(Locale.ROOT, headroom) +
            if (jpeg.startsWith("queued")) LoficJpegQueue.userHint(context) else "JPEG $jpeg"
    }

    /**
     * Measurement line for the noise model (LOFIC_STATS): over the middle 1024x768 pixels, for the Long and the Short
     * and each of the four CFA positions, the mean of the raw values (black level not subtracted, nothing clipped), their
     * spread, and the spread from differences of same-colour neighbours two columns apart (sdDiff: free of gradients
     * and shading; on a dark or flat frame it is the temporal + pixel noise). Dark frames give the read noise and the
     * black level; flat frames at several exposures give the shot-noise slope.
     */
    private fun logStats(longBytes: ByteArray, shortBytes: ByteArray, rows: Int, iso: Int, exposureNs: Long) {
        val w = 1024
        val h = minOf(768, rows - 2)
        val x0 = (LoficSetup.RAW_WIDTH - w) / 2
        val y0 = ((rows - h) / 2) and 1.inv()
        val line = IntArray(LoficSetup.RAW_WIDTH)
        val text = StringBuilder("LOFIC_STATS iso=$iso exposureNs=$exposureNs rows=$rows window=${w}x$h")
        for (stream in 0..1) {
            val sum = DoubleArray(4)
            val sum2 = DoubleArray(4)
            val sumD2 = DoubleArray(4)
            val n = LongArray(4)
            val top = IntArray(4)
            for (y in y0 until y0 + h) {
                if (stream == 0) rawLong(longBytes, y, line) else rawShort(shortBytes, y, line)
                for (x in x0 until x0 + w) {
                    val c = (y and 1) * 2 + (x and 1)
                    val v = line[x]
                    val d = (v - line[x + 2]).toDouble()
                    sum[c] += v.toDouble()
                    sum2[c] += v.toDouble() * v.toDouble()
                    sumD2[c] += d * d
                    n[c]++
                    if (v > top[c]) top[c] = v
                }
            }
            val mean = DoubleArray(4) { sum[it] / n[it] }
            val sd = DoubleArray(4) { kotlin.math.sqrt(maxOf(0.0, sum2[it] / n[it] - mean[it] * mean[it])) }
            val sdDiff = DoubleArray(4) { kotlin.math.sqrt(sumD2[it] / (2.0 * n[it])) }
            fun list(values: DoubleArray) = values.joinToString(",") { "%.2f".format(Locale.ROOT, it) }
            text.append(if (stream == 0) " long" else " short")
                .append(" mean=").append(list(mean))
                .append(" sd=").append(list(sd))
                .append(" sdDiff=").append(list(sdDiff))
                .append(" max=").append(top.joinToString(","))
        }
        Log.i(TAG, text.toString())
    }

    /**
     * Measurement line for the exposure rule and the merge band (LOFIC_BANDS), over every fourth row of the frame:
     * the Long / Short ratio in each 1000 DN band of the black-subtracted Long (a constant ratio up to the clip means
     * the Long is linear there, so the merge band can sit higher), the share of pixels where the Long or the Short
     * clip, and how far the bright end (99.9th percentile) of each sits below its clip, in EV.
     */
    private fun logBands(longBytes: ByteArray, shortBytes: ByteArray, rows: Int, iso: Int, exposureNs: Long,
                         ramp: LoficMerge.Ramp) {
        val l = IntArray(LoficSetup.RAW_WIDTH)
        val s = IntArray(LoficSetup.RAW_WIDTH)
        val longClip = LoficSetup.LONG_WHITE - LoficSetup.LONG_BLACK
        val shortClip = LoficSetup.SHORT_WHITE - LoficSetup.SHORT_BLACK
        val bands = 16
        val sumL = DoubleArray(bands)
        val sumS = DoubleArray(bands)
        val count = LongArray(bands)
        val longHistogram = LongArray(256)
        val shortHistogram = LongArray(1024)
        var total = 0L
        var longClipped = 0L
        var shortClipped = 0L
        var y = 0
        while (y < rows) {
            rawLong(longBytes, y, l)
            rawShort(shortBytes, y, s)
            for (x in 0 until LoficSetup.RAW_WIDTH) {
                val lv = l[x] - LoficSetup.LONG_BLACK
                val sv = s[x] - LoficSetup.SHORT_BLACK
                total++
                longHistogram[(l[x] shr 6).coerceIn(0, 255)]++
                shortHistogram[s[x].coerceIn(0, 1023)]++
                if (sv >= shortClip) shortClipped++
                if (lv >= longClip) {
                    longClipped++
                } else if (lv >= 0) {
                    val band = minOf(bands - 1, lv / 1000)
                    sumL[band] += lv.toDouble()
                    sumS[band] += sv.toDouble()
                    count[band]++
                }
            }
            y += 4
        }
        fun percentile(histogram: LongArray): Int {
            val above = maxOf(1L, total / 1000L)
            var seen = 0L
            var i = histogram.size - 1
            while (i > 0) {
                seen += histogram[i]
                if (seen >= above) break
                i--
            }
            return i
        }
        val longTop = percentile(longHistogram) * 64 + 32 - LoficSetup.LONG_BLACK
        val shortTop = percentile(shortHistogram) - LoficSetup.SHORT_BLACK
        val longHeadroom = log2(longClip.toDouble() / maxOf(1, longTop))
        val shortHeadroom = log2(shortClip.toDouble() / maxOf(1, shortTop))
        val ratios = (0 until bands).joinToString(" ") { b ->
            val ratio = if (count[b] >= 2000 && sumS[b] > 0.0) "%.1f".format(Locale.ROOT, sumL[b] / sumS[b]) else "-"
            "${b}k=$ratio:${count[b]}"
        }
        Log.i(TAG, ("LOFIC_BANDS iso=$iso exposureNs=$exposureNs ramp=${ramp.lo.toInt()}-${ramp.hi.toInt()} " +
            "longClipped=%.4f shortClipped=%.5f longTop=$longTop longHeadroomEv=%.2f shortTop=$shortTop " +
            "shortHeadroomEv=%.2f ratio ").format(Locale.ROOT, longClipped.toDouble() / maxOf(1L, total),
            shortClipped.toDouble() / maxOf(1L, total), longHeadroom, shortHeadroom) + ratios)
    }

    /** One RAW14 row (7 bytes per 4 pixels) as the sensor wrote it: no black level, no clip. */
    private fun rawLong(src: ByteArray, row: Int, out: IntArray) {
        var o = row * LoficSetup.LONG_ROW_BYTES
        var x = 0
        while (x < LoficSetup.RAW_WIDTH) {
            val lsb = (src[o + 4].toInt() and 0xff) or ((src[o + 5].toInt() and 0xff) shl 8) or
                ((src[o + 6].toInt() and 0xff) shl 16)
            for (i in 0 until 4) out[x + i] = ((src[o + i].toInt() and 0xff) shl 6) or ((lsb shr (6 * i)) and 63)
            o += 7
            x += 4
        }
    }

    /** One RAW10 row (5 bytes per 4 pixels) as the sensor wrote it: no black level. */
    private fun rawShort(src: ByteArray, row: Int, out: IntArray) {
        var o = row * LoficSetup.SHORT_ROW_BYTES
        var x = 0
        while (x < LoficSetup.RAW_WIDTH) {
            val lsb = src[o + 4].toInt() and 0xff
            for (i in 0 until 4) out[x + i] = ((src[o + i].toInt() and 0xff) shl 2) or ((lsb shr (2 * i)) and 3)
            o += 5
            x += 4
        }
    }

    /** Queues the DNG's JPEG (Renderer: import, current look, JPEG export), as the LOFIC screen does. */
    private fun queueJpeg(context: Context, uri: android.net.Uri, name: String, tone: LoficToneSettings): String = try {
        LoficJpegQueue.add(context, uri, name, kotlinx.coroutines.CompletableDeferred(tone))
    } catch (e: Exception) {
        Log.w(TAG, "jpeg", e)
        "failed (${e.message?.replace("%", " pct")})"
    }
}
