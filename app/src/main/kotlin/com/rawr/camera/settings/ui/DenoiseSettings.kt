package com.rawr.camera.settings.ui

import androidx.compose.runtime.Composable
import com.rawr.camera.settings.architecture.*
import com.rawr.camera.settings.model.*

@Composable
internal fun DenoiseSettings(state: SettingsUiState, dispatch: SettingsDispatch) {
    SettingsPageContainer {
        DenoiseGroup(state, dispatch)
    }
}

@Composable
internal fun DenoiseGroup(state: SettingsUiState, dispatch: SettingsDispatch) {
    val v = state.values
    SettingsGroup(
        description = "Removes colour noise only; luma grain and detail are kept. The noise level is measured from " +
            "each image, so there is nothing to tune. Photo covers single frames and multiframe merges."
    ) {
        PhotoVideoTargetSelector(
            photoOn = v.photoDenoise is DenoiseConfig.Wavelet,
            videoOn = v.videoDenoiseEnabled,
            onPhotoChange = { dispatch.invoke(SetPhotoDenoiseEnabled(it)) },
            onVideoChange = { dispatch.invoke(SetVideoDenoiseEnabled(it)) }
        )
    }
}
