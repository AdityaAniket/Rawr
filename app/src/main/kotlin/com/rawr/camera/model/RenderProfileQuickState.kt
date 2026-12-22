package com.rawr.camera.model

import com.rawr.camera.settings.model.AgxPreset
import com.rawr.camera.settings.model.ColorRenderProfile
import com.rawr.camera.settings.model.VideoLogProfile

sealed interface RenderProfileSelection {
    data class BuiltIn(val profile: ColorRenderProfile) : RenderProfileSelection
    data class Imported(val profileId: String) : RenderProfileSelection
    data class Log(val profile: VideoLogProfile) : RenderProfileSelection
    /** Each AgX preset is its own picker entry on the AgX render profile. */
    data class Agx(val preset: AgxPreset) : RenderProfileSelection
    data class SavedAgx(val lookId: String) : RenderProfileSelection
    /** The look engine's whole look, replaced by an edit from the capture strip. */
    data class Look(val look: com.rawr.camera.settings.model.LookSettings) : RenderProfileSelection

    /** Look library commands from the capture screen: pick a saved look, or save / revert the one in use. */
    data class SavedLook(val id: String) : RenderProfileSelection
    data object SaveLook : RenderProfileSelection
    data class SaveLookAsNew(val name: String) : RenderProfileSelection
    data object RevertLook : RenderProfileSelection
    /** Brings back the tweak a look switch or Revert dropped a moment ago. */
    data object UndoLookDiscard : RenderProfileSelection

    val key: String get() = when (this) {
        is BuiltIn -> when (profile) {
            ColorRenderProfile.RawrBase -> "base"
            else -> "builtin_${profile.name}"
        }
        is Imported -> profileId
        is Log -> "log_${profile.name}"
        is Agx -> "agx_${preset.name}"
        is SavedAgx -> "agx_look_$lookId"
        is Look -> "look_engine"
        is SavedLook -> "saved_look_$id"
        SaveLook -> "save_look"
        is SaveLookAsNew -> "save_look_as_new"
        RevertLook -> "revert_look"
        UndoLookDiscard -> "undo_look_discard"
    }
}

/**
 * [enabled] false (Rawr 17U fork): shown greyed and not picked by a tap - an HDR profile in the LOG row while the codec
 * key is not on its format (CaptureSettingsProjection.hdrProfileSelectable).
 */
data class RenderProfileQuickOption(val id: RenderProfileSelection, val label: String, val enabled: Boolean = true)

/** AgX controls for the strip's AgX sections while an AgX preset is active. */
data class AgxQuickState(
    val values: com.rawr.camera.settings.model.AgxValues,
    val defaults: com.rawr.camera.settings.model.AgxValues
) {
    val modified: Boolean get() = com.rawr.camera.settings.model.AgxCatalog.all.any {
        !it.isDefault(values.valueOf(it.parameter), defaults.valueOf(it.parameter))
    }
}

data class RenderProfileQuickState(
    val options: List<RenderProfileQuickOption> = listOf(
        RenderProfileQuickOption(RenderProfileSelection.BuiltIn(ColorRenderProfile.RawrBase), "RAWR NTRL")),
    val selectedId: RenderProfileSelection = RenderProfileSelection.BuiltIn(ColorRenderProfile.RawrBase),
    val log: Boolean = false,
    val locked: Boolean = false,
    val agx: AgxQuickState? = null,
    /** The look engine's look while the engine is on (the strip edits it); null otherwise. */
    val look: com.rawr.camera.settings.model.LookSettings? = null,
    /** The looks shown on the capture screen, in list order (engine on). */
    val looks: List<LookQuickItem> = emptyList(),
    val activeLookId: String? = null,
    /** The look in use has changes that are not saved. */
    val lookModified: Boolean = false,
    /** The look in use is built in: it cannot be saved over, only saved as a new look. */
    val lookBuiltIn: Boolean = false,
    /** The look in use as saved in the library (what the strip resets to); null when it is not saved. */
    val savedLook: com.rawr.camera.settings.model.LookSettings? = null,
    /** Changes were just dropped and can still be brought back. */
    val lookDiscarded: Boolean = false
)

data class LookQuickItem(val id: String, val name: String, val film: Boolean, val builtIn: Boolean = false)
