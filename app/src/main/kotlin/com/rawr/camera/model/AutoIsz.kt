package com.rawr.camera.model

/**
 * Rawr 17U fork, from Steve's patch v70 (CameraZero.inl iszTickLocked), here with the lenses of FixedIsz.kt: a zoom that rests at 2x or
 * more on the 1x, or at 8.6x or more on the tele (its optics at 100 mm), goes on in the sensor's in-sensor zoom at the same
 * framing. His limits: 1/30 s at ISO 3200 to enter (darker, its unbinned pixels gain nothing), three times that to
 * leave; not above 30 fps; in video only with the option on. A lens picked by its button stays, in the dark too.
 */
object AutoIsz {
    const val REST_MS = 250L
    /** Just over the 1.9996 the zoom dial waits at on its way out (MainActivity, sticky): there it asked for the in-sensor zoom again. */
    const val FROM = 1.9999f
    /** A finger that rests still trembles: this much change is a rest. */
    const val REST_SHARE = 0.03f
    /** On the way down it is one only when nearly still: a slow way down through 2x counted as a rest (Paulo's log, Dec 28). */
    const val REST_SHARE_FALLING = 0.01f
    const val MAX_MS_ISO = 100_000.0

    /** The in-sensor zoom lens in use because the zoom rested there, not by its button. */
    @Volatile var entered: String? = null

    data class Now(val lensId: String, val zoom: Float, val teleMm: Int, val allowed: Boolean, val msIso: Double?)

    /**
     * Whether the light read can be trusted to enter: a lens just switched to starts at an exposure that is still on its way (1/15 s
     * ISO 409 in the dark, 12750 a moment later; Paulo's recording, Dec 28). Broad daylight needs no wait.
     */
    fun settled(msIso: Double, before: Double, sinceLensMs: Long): Boolean =
        msIso < 1_000.0 || sinceLensMs > 4_000L ||
            sinceLensMs > 1_500L && before > 0.0 && kotlin.math.abs(msIso / before - 1.0) < 0.12

    /** The lens to go to; null: stay. */
    fun next(now: Now): String? {
        val parent = FixedIsz.parent(now.lensId)
        if (parent != null) return parent.takeIf {
            entered == now.lensId && (!now.allowed || (now.msIso ?: 0.0) > 3 * MAX_MS_ISO)
        }
        if (!FixedIsz.on || !now.allowed || now.zoom < FROM || (now.msIso ?: Double.MAX_VALUE) > MAX_MS_ISO) return null
        return when {
            now.lensId == "1x Normal" -> "1x ISZ"
            now.lensId == "Tele Normal" && now.teleMm >= TeleOpticalZoom.MAX_MM -> "Tele ISZ"
            else -> null
        }
    }
}

/** Since when the zoom rests, and whether it last went down (by a hundredth and more: less is a trembling finger). */
class ZoomRest {
    var falling = false
        private set
    var sinceMs = 0L
        private set
    private var lens: String? = null
    private var rest = 0f
    private var high = 0f
    private var low = 0f

    fun update(lensId: String, zoom: Float, nowMs: Long) {
        if (lensId != lens) {  // each lens counts from its own 1x: the direction stays, the rest starts over
            lens = lensId
            high = zoom
            low = zoom
            rest = 0f
        }
        if (zoom < high * 0.99f) {
            falling = true
            high = zoom
            low = zoom
        } else if (zoom > low * 1.01f) {
            falling = false
            high = zoom
            low = zoom
        }
        val share = if (falling) AutoIsz.REST_SHARE_FALLING else AutoIsz.REST_SHARE
        if (rest <= 0f || kotlin.math.abs(zoom / rest - 1f) >= share) {
            rest = zoom
            sinceMs = nowMs
        }
    }
}
