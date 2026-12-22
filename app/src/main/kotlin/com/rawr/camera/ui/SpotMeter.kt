package com.rawr.camera.ui

import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import com.rawr.camera.architecture.ActivateSpotAe
import com.rawr.camera.architecture.CancelSpotAe
import com.rawr.camera.architecture.CaptureDispatch
import com.rawr.camera.model.CaptureUiState
import com.rawr.camera.model.ExposureMode
import com.rawr.camera.model.ViewfinderQuickState
import com.rawr.camera.settings.model.RawrMetering

/*
 * METER → Spot. Rawr 17U fork, from apos-fandango's Rawr X14U (b061d563, Dec 19): a tap that focuses also meters
 * there (the AE circle), in A; picked, the spot starts where focus is; left, the spot goes. Our long press is
 * unchanged (it still meters a spot without moving focus). Night keeps its own exposure.
 */

internal fun spotMeterOn(state: CaptureUiState, quick: ViewfinderQuickState, night: Boolean): Boolean =
    !night && quick.rawrAe.enabled && quick.rawrAe.metering == RawrMetering.Spot &&
        state.exposureControl.mode == ExposureMode.Auto

/** Starts and ends the spot as METER goes to Spot and away; returns whether a focus tap should meter there too. */
@Composable
internal fun SpotMeterFollowsFocus(state: CaptureUiState, quick: ViewfinderQuickState, dispatch: CaptureDispatch): Boolean {
    val night by com.rawr.camera.night.NightSettings.modeOn.collectAsState()
    val on = spotMeterOn(state, quick, night)
    var startedHere by remember { mutableStateOf(false) }
    LaunchedEffect(on) {
        if (on) {
            if (!state.spotAe.active) dispatch(ActivateSpotAe(state.focus.target))
            startedHere = true
        } else if (startedHere) {
            startedHere = false
            if (state.spotAe.active) dispatch(CancelSpotAe)
        }
    }
    return on
}
