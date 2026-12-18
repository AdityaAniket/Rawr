package com.rawr.camera.pano

import android.content.Context
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.launch

/**
 * Rawr 17U fork: the PANO tab (Paulo, Dec 13: five fixed tabs). Photo with apos-fandango's Pano (rawr-xiaomi14u):
 * the shutter starts a set, frames take themselves when the phone holds still on the next place, the shutter ends it,
 * and the set's JPEGs are stitched on the phone (PanoMerger, OpenCV in librawrcam_pano). Not kept across launches.
 */
object PanoMode {
    private val onFlow = MutableStateFlow(false)
    val on: StateFlow<Boolean> = onFlow.asStateFlow()
    fun setOn(value: Boolean) { onFlow.value = value }

    /** The set in progress (state for the overlay and the strip). */
    internal val set = com.rawr.camera.ui.PanoSet()

    /** What the shutter does in PANO; set by the overlay while it is shown. */
    @Volatile var shutter: (() -> Unit)? = null

    private val statusFlow = MutableStateFlow<String?>(null)
    /** The merge's progress or result, for the viewfinder (clears a few seconds after the end). */
    val status: StateFlow<String?> = statusFlow.asStateFlow()

    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main)
    private var merger: PanoMerger? = null
    private var statusClear: Job? = null

    fun attach(context: Context) {
        if (merger == null) merger = PanoMerger(context.applicationContext)
    }

    /** True when the press went to PANO. */
    fun press(): Boolean {
        if (!onFlow.value) return false
        shutter?.invoke()
        return true
    }

    fun merge(tag: String, frames: Int, startedAtMillis: Long, spanDegrees: Float, vertical: Boolean,
              orientations: List<FloatArray?>, fovShortDeg: Float) {
        val m = merger ?: return
        if (frames < 2 || tag.isEmpty()) return
        scope.launch {
            m.merge(tag, frames, startedAtMillis, spanDegrees, PanoProjection.Auto, keepFrames = true,
                fillEdges = false, vertical = vertical, orientations = orientations, fovShortDeg = fovShortDeg) { message ->
                statusClear?.cancel()
                statusFlow.value = message
                android.util.Log.i("RawrPano", "PANO_STATUS ${message ?: "-"}")
                if (message != null && !message.endsWith("…")) {
                    statusClear = scope.launch {
                        delay(6_000L)
                        statusFlow.value = null
                    }
                }
            }
        }
    }
}
