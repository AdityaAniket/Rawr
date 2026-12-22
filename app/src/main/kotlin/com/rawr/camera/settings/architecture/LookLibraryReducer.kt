package com.rawr.camera.settings.architecture

import com.rawr.camera.settings.model.*

/** Edits of the look library and of the look in use. */
internal fun reduceLookLibrary(state: SettingsUiState, action: SettingsApplicationAction): SettingsUiState {
    val v = state.values.withLookLibraryReady()
    val library = v.lookLibrary
    val next: SettingsValues = when (action) {
        is SelectLook -> v.selectingLook(action.id)
        is SaveLookAsNew -> v.savingLookAsNew(action.name)
        SaveActiveLook -> v.savingActiveLook()
        RevertLook -> v.revertingLook()
        is AddLookToLibrary -> v.copy(lookLibrary = library.add(action.name, action.look))
        is ImportLookWithLuts -> v.copy(
            userLutProfiles = v.userLutProfiles + action.profiles.filter { p -> v.userLutProfiles.none { it.id == p.id } },
            lookLibrary = library.add(action.name, action.look)
        )
        is DuplicateLook -> v.copy(lookLibrary = library.duplicate(action.id))
        is RenameLook -> v.copy(lookLibrary = library.rename(action.id, action.name))
        is DeleteLook -> v.withLookLibrary(library.delete(action.id))
        is MoveLook -> v.copy(lookLibrary = library.move(action.from, action.to))
        is SetLookEnabled -> v.withLookLibrary(library.setEnabled(action.id, action.enabled))
        is SetRextoneReferences -> v.copy(rextoneReferences = LookReference.tidy(action.references))
        else -> v
    }
    return state.withValues(next)
}
