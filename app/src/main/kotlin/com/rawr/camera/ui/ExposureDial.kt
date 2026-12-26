package com.rawr.camera.ui

import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import com.rawr.camera.model.DiscreteExposureCapability
import com.rawr.camera.model.ExposureStops.dial
import com.rawr.camera.settings.model.ExposureStep

/** Rawr 17U fork (asked for by iG0Lka): Settings > Exposure > ISO and Shutter Steps, for the capture screen's controls. */
internal object ExposureDial {
    var step by mutableStateOf(ExposureStep.Third)
}

/** The values the controls step through (ExposureStops.dial), with the step chosen in Settings. */
@Composable
internal fun rememberDial(capability: DiscreteExposureCapability): DiscreteExposureCapability {
    val step = ExposureDial.step
    return remember(capability, step) { capability.dial(step) }
}
