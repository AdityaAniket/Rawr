package com.rawr.camera.settings.architecture

import com.rawr.camera.settings.model.*

/** Edits owned by the app settings feature. */
internal fun reduceAppSettings(
    state: SettingsUiState, action: SettingsApplicationAction
): SettingsUiState = when (action) {
    is SetSaveLocationTree -> {
        state.withValues(state.values.copy(saveLocationId = "storage.tree:${action.treeUri}"))
    }

    is SetPipelineDiagnosticsEnabled -> {
        state.withValues(state.values.copy(pipelineDiagnosticsEnabled = action.enabled))
    }

    is SetExperimentalZeroCopyEnabled -> {
        state.withValues(state.values.copy(experimentalZeroCopyEnabled = action.enabled))
    }

    is SetSaveBaseDng -> state.withValues(state.values.copy(saveBaseDng = action.enabled))
    is SetZoomDetail -> state.withValues(state.values.copy(zoomDetail = action.enabled))

    is SetExperimentalMultiframeEnabled -> {
        state.withValues(state.values.copy(experimentalMultiframeEnabled = action.enabled))
    }

    is SetUltraHdrEnabled -> {
        state.withValues(state.values.copy(ultraHdrEnabled = action.enabled))
    }

    is SetShutterSound -> state.withValues(state.values.copy(shutterSound = action.enabled))
    is SetShutterSoundFollowSystem -> state.withValues(state.values.copy(shutterSoundFollowSystem = action.enabled))
    is SetVoiceShutter -> state.withValues(state.values.copy(voiceShutter = action.enabled))
    is SetAutoTrigger -> state.withValues(state.values.copy(autoTrigger = action.id.coerceIn(0, 6)))
    is SetWatchRemote -> state.withValues(state.values.copy(watchRemote = action.enabled))
    is SetTeleZoomStyle -> state.withValues(state.values.copy(teleZoomStyle = action.id))
    is SetTeleZoomAlwaysOn -> state.withValues(state.values.copy(teleZoomAlwaysOn = action.enabled))
    is SetPriorityToggleStyle -> state.withValues(state.values.copy(priorityToggleStyle = action.id))
    is SetPriorityToggleIso -> state.withValues(state.values.copy(priorityToggleIso = action.iso))
    is SetPriorityToggleShutter -> state.withValues(state.values.copy(priorityToggleShutterNs = action.ns))

    is SetAePriorityDisabled -> {
        state.withValues(state.values.copy(aePriorityDisabled = action.disabled))
    }

    is SetFaceDetectionEnabled -> {
        state.withValues(state.values.copy(faceDetectionEnabled = action.enabled))
    }

    is SetRawrAeSettings -> {
        state.withValues(state.values.copy(rawrAe = action.value))
    }

    is SetPersistentEngineEnabled -> {
        state.withValues(state.values.copy(persistentEngineEnabled = action.enabled))
    }

    is SetLookEngineEnabled -> {
        state.withValues(state.values.copy(lookEngineEnabled = action.enabled).withLookLibraryReady())
    }

    is SetLook -> {
        state.withValues(state.values.copy(look = action.look))
    }

    is SetCustomGpuDriverEnabled -> {
        state.withValues(
            state.values.copy(
                customGpuDriverEnabled =
                    action.enabled && state.values.customGpuDriverName != null
            )
        )
    }

    is SetCustomGpuDriverInstalled -> {
        state.withValues(state.values.copy(customGpuDriverName = action.displayName))
    }

    is SetPersistZslRingEnabled -> {
        state.withValues(state.values.copy(persistZslRingEnabled = action.enabled))
    }

    is SetPersistZslRingOnShutterEnabled -> {
        state.withValues(state.values.copy(persistZslRingOnShutterEnabled = action.enabled))
    }

    else -> error("Unsupported app settings action: $action")
}
