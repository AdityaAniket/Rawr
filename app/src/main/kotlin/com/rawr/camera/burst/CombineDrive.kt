package com.rawr.camera.burst

import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow

/**
 * Rawr 17U fork: DRIVE on DOUBLE (a double exposure) or DIPTYCH (two half frames side by side), made from the two
 * photos' RAW before any processing (native CombineSession / CombineMath). A press takes the first photo, the next
 * press the second; the two are ordinary photos (single frames, saved as usual) and the combined one is saved after
 * them, its name ending in _DOUBLE or _DIPTYCH. The set runs in the capture screen's controller; this is its state.
 */
object CombineDrive {
    const val DOUBLE = 1
    const val DIPTYCH = 2

    fun name(kind: Int): String = if (kind == DIPTYCH) "DIPTYCH" else "DOUBLE"

    /**
     * A set under way: [taken] photos of 2 in; [busy] while a photo or the result is being taken; DOUBLE's first
     * photo as a picture for the viewfinder's ghost ([ghost], ARGB, the sensor's way up).
     */
    data class Run(
        val kind: Int,
        val taken: Int = 0,
        val busy: Boolean = false,
        val ghostWidth: Int = 0,
        val ghostHeight: Int = 0,
        val ghost: IntArray? = null,
        val version: Int = 0
    )

    private val runFlow = MutableStateFlow<Run?>(null)
    val run: StateFlow<Run?> = runFlow.asStateFlow()
    private val lastFlow = MutableStateFlow("")
    /** The last set's result as the row shows it ("saved", a failure), for a few seconds. */
    val last: StateFlow<String> = lastFlow.asStateFlow()

    /** A set's photos are being taken: single frames, never a merge (StillCaptureCoordinator). */
    @Volatile var shooting = false

    internal fun set(run: Run?) { runFlow.value = run }
    internal fun finished(result: String) {
        runFlow.value = null
        lastFlow.value = result
    }
}
