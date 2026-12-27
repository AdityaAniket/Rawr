package com.rawr.camera.video

import android.content.Context
import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import android.os.Handler
import android.os.HandlerThread

/**
 * Feeds raw high-rate gyroscope (~400 Hz with HIGH_SAMPLING_RATE_SENSORS, 200 Hz fallback) and gravity samples on a
 * dedicated sensor thread into the native 3D quaternion (SO(3)) stabiliser (geometry/Stabilizer.h).
 *
 * All integration, critically damped pan-intent/pan-stop smoothing, complementary horizon levelling, and rolling-shutter
 * slice solving happen in C++ with zero JNI polling round-trips.
 */
internal class StabilizerSensor(context: Context) : SensorEventListener {
    private val appContext = context.applicationContext
    private val manager = context.getSystemService(SensorManager::class.java)
    private val gyro = manager?.getDefaultSensor(Sensor.TYPE_GYROSCOPE)
    private val gravity = manager?.getDefaultSensor(Sensor.TYPE_GRAVITY)
    /** Rawr 17U fork: the phone has a gyro (the stabilisation can run); Open Gate's crop follows it (VideoStabCrop). */
    val available: Boolean get() = gyro != null

    @Volatile private var enabled = false
    private var listeningGyro = false
    private var listeningGravity = false
    private var sensorThread: HandlerThread? = null
    private var sensorHandler: Handler? = null

    private fun ensureHandler(): Handler {
        sensorHandler?.let { return it }
        val thread = HandlerThread("RawrStabilizerImu").apply { start() }
        sensorThread = thread
        return Handler(thread.looper).also { sensorHandler = it }
    }

    private fun registerHighRate(sensor: Sensor, preferredUs: Int, fallbackUs: Int, handler: Handler): Boolean {
        val m = manager ?: return false
        return try {
            m.registerListener(this, sensor, preferredUs, handler)
        } catch (_: SecurityException) {
            runCatching { m.registerListener(this, sensor, fallbackUs, handler) }.getOrDefault(false)
        }
    }

    @Synchronized
    fun configure(on: Boolean, smoothingSeconds: Float, levelHorizon: Boolean = false, zoom: Float = 1.0f) {
        val tau = smoothingSeconds.coerceAtLeast(0.1f)
        val want = on && gyro != null
        val wantHorizon = want && levelHorizon && gravity != null

        // Stabilisation lab crop override (0 = the mode's own).
        val crop = lab(appContext).cropZoom.takeIf { it > 0f } ?: zoom
        runCatching { NativeStabilizer.configure(tau, wantHorizon, crop) }
        pushLab(appContext)
        pushImageStab(appContext)

        if (want && !listeningGyro) {
            val handler = ensureHandler()
            listeningGyro = registerHighRate(gyro!!, preferredUs = 2_500, fallbackUs = 5_000, handler = handler)
        } else if (!want && listeningGyro) {
            manager?.unregisterListener(this, gyro)
            listeningGyro = false
        }

        val active = want && listeningGyro
        if (wantHorizon && active && !listeningGravity) {
            val handler = ensureHandler()
            listeningGravity = registerHighRate(gravity!!, preferredUs = 10_000, fallbackUs = 10_000, handler = handler)
        } else if ((!wantHorizon || !active) && listeningGravity) {
            manager?.unregisterListener(this, gravity)
            listeningGravity = false
        }

        enabled = active
        runCatching { NativeStabilizer.setEnabled(active) }
        StabilizerState.setActive(active)
        if (!active) StabilizerState.setApplied(false)

        if (!active && !listeningGravity) {
            sensorThread?.quitSafely()
            sensorThread = null
            sensorHandler = null
        }
    }

    @Synchronized
    fun close() {
        configure(false, 1.0f, false)
    }

    private var appliedCountdown = 0

    override fun onSensorChanged(event: SensorEvent) {
        if (!enabled || event.values.size < 3) return
        when (event.sensor.type) {
            Sensor.TYPE_GYROSCOPE -> {
                runCatching {
                    NativeStabilizer.pushGyro(event.timestamp, event.values[0], event.values[1], event.values[2])
                }
                // Whether recorded frames are really being warped, a few times a second: OIS goes off only then.
                if (--appliedCountdown <= 0) {
                    appliedCountdown = 50
                    StabilizerState.setApplied(runCatching { NativeStabilizer.applied() }.getOrDefault(false))
                }
            }
            Sensor.TYPE_GRAVITY -> {
                runCatching {
                    NativeStabilizer.pushGravity(event.timestamp, event.values[0], event.values[1], event.values[2])
                }
            }
        }
    }

    override fun onAccuracyChanged(sensor: Sensor?, accuracy: Int) = Unit

    companion object {
        private const val PREFS = "rawr_17u"
        private const val KEY = "video_stabilisation"
        private const val KEY_HORIZON = "video_level_horizon"

        /** 0 Off, 1 Standard, 2 Strong. */
        fun mode(context: Context): Int =
            context.applicationContext.getSharedPreferences(PREFS, Context.MODE_PRIVATE).getInt(KEY, 0).coerceIn(0, 2)

        fun setMode(context: Context, mode: Int) {
            context.applicationContext.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit()
                .putInt(KEY, mode.coerceIn(0, 2)).apply()
            pushImageStab(context)
        }

        private const val KEY_IMAGE = "video_image_stab"

        /**
         * Optical + image stabilisation: lens OIS stays on (sharp frames) and the picture's own measured motion drives
         * the correction (cpp geometry/ImagePath.h), with a 20-frame look-ahead. Off: gyro only, OIS off while it runs.
         * Rawr 17U fork: off by default (mikebilly's PR #18 had it on). On the 17U at 4K60 (Dec 17) it left 13-20% of
         * the sideways motion against the gyro's 17-26%, but drew 8.6 W against 5.4 W, showed a blurry viewfinder
         * while recording (the look-ahead's second pass) and dropped more frames in the first second.
         */
        fun imageStab(context: Context): Boolean =
            context.applicationContext.getSharedPreferences(PREFS, Context.MODE_PRIVATE).getBoolean(KEY_IMAGE, false)

        fun setImageStab(context: Context, on: Boolean) {
            context.applicationContext.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit()
                .putBoolean(KEY_IMAGE, on).apply()
            pushImageStab(context)
        }

        /**
         * Rawr 17U fork: a lens whose OIS keeps working when it is asked off and reported off. The gyro alone would then
         * shake a picture OIS already steadied (Xiaomi 15 tele opened as camera 4: itzdfplayer's recordings, Dec 27,
         * moved by 96-98% of the gyro's correction; steady with Optical + image, which he confirmed). Through camera 0
         * (physical 4) that OIS is really off, so nothing changes there.
         */
        internal fun oisIgnoresOff(device: String, cameraId: String, physicalCameraId: String): Boolean =
            device == "dada" && cameraId == "4" && physicalCameraId.isBlank()

        @Volatile private var lensKeepsOis = false

        /** The lens in use changed: such a lens gets Optical + image stabilisation whatever the switch says. */
        fun setLens(context: Context, cameraId: String, physicalCameraId: String) {
            val keeps = oisIgnoresOff(android.os.Build.DEVICE, cameraId, physicalCameraId)
            if (keeps == lensKeepsOis) return
            lensKeepsOis = keeps
            pushImageStab(context)
        }

        private fun imageStabInUse(context: Context): Boolean =
            (imageStab(context) || lensKeepsOis) && mode(context) > 0

        /** Native gets it only while Stabilisation is on (Off: no tracker, OIS as set). */
        fun pushImageStab(context: Context) {
            val on = imageStabInUse(context)
            runCatching { NativeStabilizer.setImageStab(on) }
            StabilizerState.setImageStab(on)
            pushLight(context)
        }

        private const val KEY_LIGHT = "video_stab_light"

        /**
         * Rawr 17U fork: Lighter stabilisation. The frame moves in the regular pass's 2-pixel steps instead of being
         * resampled by the warp pass: no zoom, less GPU work. On the 17U at 4K60 (Dec 17, seated simulated walk) the
         * steps left 43% of the sideways motion against the warp's 32%, did not steady the roll and jumped 1.1-1.2 px
         * between frames (0.1 px with the warp), at about half the GPU work (busy x clock 267 against 449-540). Off
         * by default: Paulo found the warp's picture much better.
         */
        fun light(context: Context): Boolean =
            context.applicationContext.getSharedPreferences(PREFS, Context.MODE_PRIVATE).getBoolean(KEY_LIGHT, false)

        fun setLight(context: Context, on: Boolean) {
            context.applicationContext.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit()
                .putBoolean(KEY_LIGHT, on).apply()
            pushLight(context)
        }

        /** In use only with gyro stabilisation alone: Level horizon turns the frame and the image path warps it. */
        fun lightInUse(context: Context): Boolean =
            light(context) && mode(context) > 0 && !imageStabInUse(context) && !levelHorizon(context)

        fun pushLight(context: Context) {
            runCatching { NativeStabilizer.setLightSteps(lightInUse(context)) }
        }

        /** The crop zoom the stabiliser runs with: none while the lighter steps are in use (they do not resample). */
        fun zoomInUse(context: Context, mode: Int): Float = if (lightInUse(context)) 1.0f else zoomFactor(mode)

        fun levelHorizon(context: Context): Boolean =
            context.applicationContext.getSharedPreferences(PREFS, Context.MODE_PRIVATE).getBoolean(KEY_HORIZON, false)

        fun setLevelHorizon(context: Context, on: Boolean) {
            context.applicationContext.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit()
                .putBoolean(KEY_HORIZON, on).apply()
            pushLight(context)
        }

        // Stabilisation lab (Settings > Video encoder): experimental parts, A/B testable without a reinstall.
        private const val KEY_LAB_WIDE_ROLL = "stab_lab_wide_roll"
        // v2: look-ahead is on by default (10 frames); the old key kept 0 for anyone who never opened the lab.
        // v3 (Rawr 17U fork, Dec 17): off by default again - with the look-ahead the viewfinder while recording is its
        // small second pass (blurry) and the take draws about 1 W more.
        private const val KEY_LAB_LOOKAHEAD = "stab_lab_lookahead_v3"
        private const val KEY_LAB_LA_CAP = "stab_lab_lookahead_cap_ms"
        private const val KEY_LAB_GYRO_OFFSET = "stab_lab_gyro_offset_us"
        private const val KEY_LAB_CROP = "stab_lab_crop_zoom"
        private const val KEY_LAB_DIAG = "stab_lab_diag_log"
        private const val KEY_LAB_OIS_DIAG = "stab_lab_ois_diag"
        private const val KEY_LAB_VIDEO_AE = "stab_lab_video_ae_responsive"

        /** Look-ahead choices in frames; 0 = off. The smoothing window itself is capped at 0.15 s (native). */
        val LOOKAHEAD_CHOICES = listOf(0, 6, 10, 20)
        /** Look-ahead averaging window cap (ms). */
        val LOOKAHEAD_CAP_CHOICES = listOf(150, 250, 333)
        /** Gyro <-> frame time offset (us); + uses later gyro. Measured from the diagnostic log. */
        val GYRO_OFFSET_CHOICES = listOf(-10_000, -5_000, 0, 5_000, 10_000, 15_000, 20_000)
        /** Crop zoom for margin room; 0 = the Stabilisation mode's own (Standard 1.20x, Strong 1.25x). */
        val CROP_CHOICES = listOf(0f, 1.10f, 1.15f, 1.20f, 1.25f)

        data class Lab(
            val wideRoll: Boolean = true,
            val lookaheadFrames: Int = 0,
            val lookaheadCapMs: Int = 150,
            val gyroOffsetUs: Int = 0,
            val cropZoom: Float = 0f,
            /** Save <video>.stab.csv (gyro, frame timing, applied correction) beside each recording. */
            val diagLog: Boolean = com.rawr.camera.BuildConfig.DEBUG,
            val oisDiagnostics: Boolean = com.rawr.camera.BuildConfig.DEBUG,
            /** Rawr AE in video: responsive (true) or upstream's slow, eased behaviour. */
            val videoAeResponsive: Boolean = true
        )

        fun lab(context: Context): Lab {
            val p = context.applicationContext.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
            return Lab(
                wideRoll = p.getBoolean(KEY_LAB_WIDE_ROLL, true),
                lookaheadFrames = p.getInt(KEY_LAB_LOOKAHEAD, 0).let { if (it in LOOKAHEAD_CHOICES) it else 0 },
                lookaheadCapMs = p.getInt(KEY_LAB_LA_CAP, 150).let { if (it in LOOKAHEAD_CAP_CHOICES) it else 150 },
                gyroOffsetUs = p.getInt(KEY_LAB_GYRO_OFFSET, 0).coerceIn(-50_000, 50_000),
                cropZoom = p.getFloat(KEY_LAB_CROP, 0f).let { if (it == 0f || it in 1.0f..1.25f) it else 0f },
                diagLog = p.getBoolean(KEY_LAB_DIAG, com.rawr.camera.BuildConfig.DEBUG),
                oisDiagnostics = p.getBoolean(KEY_LAB_OIS_DIAG, com.rawr.camera.BuildConfig.DEBUG),
                videoAeResponsive = p.getBoolean(KEY_LAB_VIDEO_AE, true)
            )
        }

        /** Saves the lab settings and hands them to the native stabiliser (used from the next recording). */
        fun setLab(context: Context, lab: Lab) {
            context.applicationContext.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit()
                .putBoolean(KEY_LAB_WIDE_ROLL, lab.wideRoll)
                .putInt(KEY_LAB_LOOKAHEAD, lab.lookaheadFrames)
                .putInt(KEY_LAB_LA_CAP, lab.lookaheadCapMs)
                .putInt(KEY_LAB_GYRO_OFFSET, lab.gyroOffsetUs)
                .putFloat(KEY_LAB_CROP, lab.cropZoom)
                .putBoolean(KEY_LAB_DIAG, lab.diagLog)
                .putBoolean(KEY_LAB_OIS_DIAG, lab.oisDiagnostics)
                .putBoolean(KEY_LAB_VIDEO_AE, lab.videoAeResponsive)
                .apply()
            pushLab(context)
        }

        fun pushLab(context: Context) {
            val lab = lab(context)
            runCatching {
                NativeStabilizer.setTuning(
                    lab.wideRoll, lab.lookaheadFrames, lab.oisDiagnostics, lab.videoAeResponsive,
                    lab.gyroOffsetUs, lab.lookaheadCapMs
                )
            }
        }

        /** The values the stabiliser really uses (an adb debug.rawr.stab_* property overrides the app), or null. */
        fun effectiveLab(context: Context? = null): Lab? = runCatching {
            val v = NativeStabilizer.effectiveTuning()
            val app = context?.let { lab(it) } ?: Lab()
            app.copy(
                wideRoll = v[0] != 0,
                lookaheadFrames = v[1],
                oisDiagnostics = v[2] != 0,
                videoAeResponsive = v.getOrElse(3) { 1 } != 0,
                gyroOffsetUs = v.getOrElse(4) { 0 },
                lookaheadCapMs = v.getOrElse(5) { 150 }
            )
        }.getOrNull()

        /** Adaptive SO(3) smoothing time constant: Standard (1.8 s) handles steady, walking, running & pans; Strong (2.4 s) is extra locked-in. */
        fun smoothingSeconds(mode: Int): Float = if (mode >= 2) 2.4f else 1.8f

        /**
         * Extra crop zoom for margin room: Standard 1.20x, Strong 1.25x (the native cap). Device clips (Dec 12): at
         * 1.10x walking kept ~1.8x the stock camera's slow sideways sway; at 1.20x it matched stock.
         */
        fun zoomFactor(mode: Int): Float = if (mode >= 2) 1.25f else 1.20f
    }
}
