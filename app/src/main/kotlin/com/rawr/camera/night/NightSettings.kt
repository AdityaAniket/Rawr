package com.rawr.camera.night

import android.content.Context
import android.content.SharedPreferences
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow

// Rawr 17U fork: from apos-fandango's rawr-xiaomi14u (Night, Dec 4-5).

/**
 * Night mode settings (kept across launches): the plan (Auto / Low light / Astro) and the TIME (Auto or
 * 30 s - 6 min). The two buttons right of and left of the shutter cycle them, like Burst's FPS / PRE.
 */
object NightSettings {
    private var prefs: SharedPreferences? = null
    private val modeFlow = MutableStateFlow(false)
    /** Rawr 17U fork: NIGHT is the mode on screen (Photo underneath); not kept across launches. */
    val modeOn: StateFlow<Boolean> = modeFlow.asStateFlow()
    fun setMode(on: Boolean) { modeFlow.value = on }
    private val familyFlow = MutableStateFlow(NightFamily.Sky)
    /**
     * Rawr 17U fork: which of the two tabs [modeOn] stands for: NIGHT (Sky) or LONG (Motion: Smooth / Light trails,
     * from apos-fandango's rawr-xiaomi14u). Each keeps its own plan and time.
     */
    val family: StateFlow<NightFamily> = familyFlow.asStateFlow()
    fun setFamily(f: NightFamily) {
        if (familyFlow.value == f) return
        familyFlow.value = f
        val p = prefs
        val plan = p?.getString(planKey(f), null)?.let { n -> NightPlan.of(f).firstOrNull { it.name == n } } ?: NightPlan.of(f).first()
        planFlow.value = plan
        timeFlow.value = savedTime(plan)
    }
    private fun planKey(f: NightFamily) = if (f == NightFamily.Sky) "plan" else "long_plan"
    private fun timeKey(plan: NightPlan) = when {
        plan == NightPlan.StarTrails -> "time_${plan.name}"  // its own TIME choices
        plan.family == NightFamily.Sky -> "time"
        else -> "long_time_${plan.name}"
    }
    private fun savedTime(plan: NightPlan): Int =
        (prefs?.getInt(timeKey(plan), NightPlanner.defaultTime(plan)) ?: NightPlanner.defaultTime(plan))
            .takeIf { it in NightPlanner.times(plan) } ?: NightPlanner.defaultTime(plan)
    private val maxShutterFlow = MutableStateFlow(Double.MAX_VALUE)
    /** Rawr 17U fork: the longest shutter the lens in use takes (seconds), for the plan (NightPlanner.plan). */
    val maxShutterS: StateFlow<Double> = maxShutterFlow.asStateFlow()
    fun setMaxShutter(s: Double) { if (s > 0.0 && maxShutterFlow.value != s) maxShutterFlow.value = s }
    private val maxIsoFlow = MutableStateFlow(0)
    /** Rawr 17U fork: the lens's highest ISO now (for [meterAtLimit] in the panel's plan). */
    val maxIso: StateFlow<Int> = maxIsoFlow.asStateFlow()
    fun setMaxIso(iso: Int) { if (iso > 0 && maxIsoFlow.value != iso) maxIsoFlow.value = iso }

    /** The viewfinder's AE at its limit: within 1/3 stop of the highest ISO, at 1/20 s or longer. */
    fun meterAtLimit(shutterS: Double, iso: Int, maxIso: Int?): Boolean =
        maxIso != null && maxIso > 0 && iso >= maxIso * 0.79 && shutterS >= 0.05
    /** Rawr 17U fork: the ISO is the user's own in these modes (NightPlanner.plan's handIso). */
    fun isoByHand(mode: com.rawr.camera.model.ExposureMode): Boolean =
        mode == com.rawr.camera.model.ExposureMode.Manual || mode == com.rawr.camera.model.ExposureMode.IsoPriority
    private val planFlow = MutableStateFlow(NightPlan.Auto)
    private val timeFlow = MutableStateFlow(0)
    val plan: StateFlow<NightPlan> = planFlow.asStateFlow()
    /** Seconds; 0 = Auto (Astro 4 min, Low light 8 frames). */
    val timeS: StateFlow<Int> = timeFlow.asStateFlow()

    /**
     * Rawr 17U fork: the cameras whose focus ASTRO / STAR TRAILS put at infinity and have not given back to AF yet; kept
     * across launches.
     */
    var focusHeldOn: Set<String>
        get() = runCatching { prefs?.getStringSet("focus_held", null)?.toSet() }.getOrNull().orEmpty()
        set(value) { prefs?.edit()?.putStringSet("focus_held", value)?.apply() }

    fun init(context: Context) {
        if (prefs != null) return
        val p = context.applicationContext.getSharedPreferences("rawr_night", Context.MODE_PRIVATE)
        prefs = p
        val f = familyFlow.value
        val plan = p.getString(planKey(f), null)?.let { n -> NightPlan.of(f).firstOrNull { it.name == n } } ?: NightPlan.of(f).first()
        planFlow.value = plan
        timeFlow.value = savedTime(plan)
    }

    /** Rawr 17U fork: PLAN / EFFECT picked from its list. */
    fun setPlan(plan: NightPlan) {
        if (plan !in NightPlan.of(familyFlow.value)) return
        planFlow.value = plan
        timeFlow.value = savedTime(plan)
        prefs?.edit()?.putString(planKey(familyFlow.value), plan.name)?.apply()
    }

    /** Rawr 17U fork: TIME / LENGTH picked from its list. */
    fun setTime(seconds: Int) {
        timeFlow.value = seconds
        prefs?.edit()?.putInt(timeKey(planFlow.value), seconds)?.apply()
    }

    fun cyclePlan() {
        val plans = NightPlan.of(familyFlow.value)
        val next = plans[(plans.indexOf(planFlow.value).coerceAtLeast(0) + 1) % plans.size]
        planFlow.value = next
        timeFlow.value = savedTime(next)
        prefs?.edit()?.putString(planKey(familyFlow.value), next.name)?.apply()
    }

    fun cycleTime() {
        val t = NightPlanner.times(planFlow.value)
        val next = t[(t.indexOf(timeFlow.value).coerceAtLeast(0) + 1) % t.size]
        timeFlow.value = next
        prefs?.edit()?.putInt(timeKey(planFlow.value), next)?.apply()
    }

    /** A double tap on PLAN / EFFECT: back to the family's first plan (AUTO, SMOOTH). */
    fun resetPlan() {
        val first = NightPlan.of(familyFlow.value).first()
        planFlow.value = first
        timeFlow.value = savedTime(first)
        prefs?.edit()?.putString(planKey(familyFlow.value), first.name)?.apply()
    }

    /** A double tap on TIME / LENGTH: back to the plan's default. */
    fun resetTime() {
        val d = NightPlanner.defaultTime(planFlow.value)
        timeFlow.value = d
        prefs?.edit()?.putInt(timeKey(planFlow.value), d)?.apply()
    }

    /** "AUTO", "30 S", "4 MIN" as on the TIME button; STAR TRAILS' 0 is "∞" (until stopped). */
    fun timeLabel(s: Int): String = when {
        s <= 0 && planFlow.value == NightPlan.StarTrails -> "∞"
        s <= 0 -> "AUTO"
        s >= 3600 && s % 3600 == 0 -> "${s / 3600} H"
        s < 60 -> "$s S"
        s % 60 == 0 -> "${s / 60} MIN"
        else -> "${s / 60}:${(s % 60).toString().padStart(2, '0')}"
    }
}

/**
 * Night: the run in progress. The controller arms it at the press with the planned shot; the still
 * capture takes [takeFrames] once (a merge of that many frames, merge on whatever the setting) and calls [acquired]
 * when the frames are in, and the controller then puts the exposure back.
 */
object NightRun {
    data class Run(val shot: NightShot, val startedAtMs: Long, val acquired: Boolean = false,
                   /** Stop pressed: the frames in are merged. */
                   val stopping: Boolean = false,
                   /** Keep the Night exposure this long after [acquired] (a single-frame fallback still to take). */
                   val holdMs: Long = 0L)

    private val runFlow = MutableStateFlow<Run?>(null)
    val run: StateFlow<Run?> = runFlow.asStateFlow()
    @Volatile private var pendingFrames: Int? = null
    @Volatile private var pendingShot: NightShot? = null

    fun arm(shot: NightShot, nowMs: Long) {
        pendingShot = shot
        pendingFrames = shot.frames
        runFlow.value = Run(shot, nowMs)
    }

    /** The frame count for the next still, once; null when no Night run is armed. */
    fun takeFrames(): Int? = pendingFrames.also { pendingFrames = null }

    /** Rawr 17U fork: the armed shot for the next still, once (LONG picks its stacker merge from the plan). */
    fun takeShot(): NightShot? = pendingShot.also { pendingShot = null; pendingFrames = null }

    /** The frames are in; [single]: none came, so the press falls back to one frame at the Night exposure. */
    fun acquired(single: Boolean = false) {
        runFlow.value = runFlow.value?.let { r ->
            r.copy(acquired = true, holdMs = if (single) (r.shot.frameShutterS * 1000).toLong() + 2_000L else 0L)
        }
    }

    fun stopping() {
        runFlow.value = runFlow.value?.copy(stopping = true)
    }

    fun clear() {
        pendingFrames = null
        pendingShot = null
        runFlow.value = null
        trailsFlow.value = null
        trailsFrames = false
    }

    /**
     * STAR TRAILS (from apos-fandango's Rawr X14U, Dec 17): the live build-up after each frame (an ARGB image, the
     * sensor's way up), the frames in and the time since the first. Null outside a STAR TRAILS run.
     */
    data class Trails(val frames: Int, val elapsedMs: Long, val width: Int = 0, val height: Int = 0,
                      val argb: IntArray? = null, val version: Int = 0, val finishing: Boolean = false,
                      val stopReason: String? = null) {
        override fun equals(other: Any?) = other is Trails && other.version == version && other.frames == frames &&
            other.elapsedMs == elapsedMs && other.finishing == finishing && other.stopReason == stopReason
        override fun hashCode() = version * 31 + frames
    }
    private val trailsFlow = MutableStateFlow<Trails?>(null)
    val trails: StateFlow<Trails?> = trailsFlow.asStateFlow()
    fun trails(t: Trails?) { trailsFlow.value = t }

    /** A STAR TRAILS run's stills are single frames (no merge), whatever the merge setting. */
    @Volatile var trailsFrames = false

    /** The phone's (battery) temperature as the Night row last read it, °C; NaN before. */
    @Volatile var phoneTempC = Float.NaN
}

/**
 * Night: the gyro as the Night screen last read it: [steady] (the STEADY tag, or "TRIPOD NEEDED") and
 * [shakeRadS] (smoothed rotation rate, logged with the plan).
 */
object NightMotion {
    data class Reading(val steady: Boolean = false, val shakeRadS: Double? = null)

    private val flow = MutableStateFlow(Reading())
    val reading: StateFlow<Reading> = flow.asStateFlow()
    fun update(r: Reading) { flow.value = r }
}

/**
 * Rawr 17U fork: what the shutter (screen or key) does in NIGHT: take the planned shot, or stop a run going (the frames
 * in are merged).
 */
object NightControl {
    fun pressAction(): com.rawr.camera.architecture.CaptureAction =
        if (NightRun.run.value != null) com.rawr.camera.architecture.StopNight
        else com.rawr.camera.architecture.StartNight(NightSettings.plan.value, NightSettings.timeS.value)
}
