package com.rawr.camera.model

/** Only values displayed in the compact monitor; this stream is collected inside the monitor slot. */
data class CaptureMonitorState(
    val exposureMode: ExposureMode,
    val whiteBalanceTemperatureK: Int,
    val whiteBalanceTint: Int,
    val exposureApplied: ExposureAppliedState,
    val focusDiopters: Float?,
    val rawFps: Double?,
    val viewfinderFps: Double?,
    val sensitivityBoost: Int?,
    /** Rawr 17U fork: the EV asked for, as on its button; null in Manual, where the meter's reading shows. */
    val requestedEv: String? = null
) {
    /**
     * With Rawr AE the app sets the shutter and ISO itself and the camera never gets the EV, so its answer is always 0: the line
     * stayed at +0.0 while the exposure moved (Paulo's recording, Dec 29).
     */
    val evOrMeterLabel: String get() = requestedEv ?: exposureApplied.evOrMeter?.displayLabel ?: "—"
}

fun CaptureUiState.monitorProjection() = CaptureMonitorState(
    exposureControl.mode, whiteBalanceTemperatureK, whiteBalanceTint, exposureApplied,
    focus.appliedFocusDiopters, rawFps, viewfinderFps, sensitivityBoost,
    if (exposureControl.mode == ExposureMode.Manual) null else capabilities.ev.candidate(exposureControl.requestedEvId)?.displayLabel
)

/** Excludes observation fields that have dedicated render slots. Applied control seeds are retained. */
fun CaptureUiState.controlProjection(): CaptureUiState = copy(
    rawFps = null,
    viewfinderFps = null,
    sensitivityBoost = null,
    faceDetections = emptyList()
)
