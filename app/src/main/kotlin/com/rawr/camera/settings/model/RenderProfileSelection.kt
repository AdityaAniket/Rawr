package com.rawr.camera.settings.model

import com.rawr.camera.model.RenderProfileSelection

fun SettingsValues.withRenderProfile(selection: RenderProfileSelection): SettingsValues = when (selection) {
    is RenderProfileSelection.Log -> if (isLogActive) copy(videoLogProfile = selection.profile) else this
    is RenderProfileSelection.BuiltIn -> {
        val allowed = listOf(ColorRenderProfile.RawrBase, if (isVideo) ColorRenderProfile.Rec709 else ColorRenderProfile.SRgb)
        if (isLogActive || selection.profile !in allowed) this
        else if (isVideo) copy(videoColorRenderProfile = selection.profile, videoUserLutProfileId = null)
        else copy(colorRenderProfile = selection.profile, selectedUserLutProfileId = null)
    }
    // With the look engine on, an AgX preset or saved AgX look is a starting point: its values go into the look.
    is RenderProfileSelection.Agx ->
        if (isLogActive) this
        else if (lookEngineEnabled) withLookAgx(AgxLookData(selection.preset, selection.preset.defaults))
        else withAgxLook(selection.preset, null)
    is RenderProfileSelection.SavedAgx -> {
        val look = agxLooks.firstOrNull { it.id == selection.lookId }
        if (isLogActive || look == null) this
        else if (lookEngineEnabled) withLookAgx(AgxLookData(look.base, look.values))
        else withAgxLook(look.base, look)
    }
    is RenderProfileSelection.Look -> copy(look = selection.look)
    is RenderProfileSelection.SavedLook -> if (lookEngineEnabled) selectingLook(selection.id) else this
    RenderProfileSelection.SaveLook -> savingActiveLook()
    is RenderProfileSelection.SaveLookAsNew -> if (lookEngineEnabled) savingLookAsNew(selection.name) else this
    RenderProfileSelection.RevertLook -> revertingLook()
    RenderProfileSelection.UndoLookDiscard -> this
    is RenderProfileSelection.Imported -> {
        if (isLogActive || userLutProfiles.none { it.id == selection.profileId && it.stages.isNotEmpty() }) this
        else if (isVideo) copy(videoColorRenderProfile = ColorRenderProfile.UserLut, videoUserLutProfileId = selection.profileId)
        else copy(colorRenderProfile = ColorRenderProfile.UserLut, selectedUserLutProfileId = selection.profileId)
    }
}

/** The look in use with AgX as its tonemap and [data] as its AgX preset and controls. */
fun SettingsValues.withLookAgx(data: AgxLookData): SettingsValues =
    copy(look = effectiveLook().copy(tonemap = LookTonemap.AgX, agx = data))
