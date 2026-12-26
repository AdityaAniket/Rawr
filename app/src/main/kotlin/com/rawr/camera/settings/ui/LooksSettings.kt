package com.rawr.camera.settings.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.material3.Checkbox
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.unit.dp
import com.rawr.camera.i18n.tr
import com.rawr.camera.settings.architecture.*
import com.rawr.camera.settings.model.*
import com.rawr.camera.settings.preferences.LookFileCodec
import com.rawr.camera.ui.icons.Icons
import com.rawr.camera.ui.icons.rounded.Add
import com.rawr.camera.ui.icons.rounded.DragHandle
import com.rawr.camera.ui.icons.rounded.Movie
import sh.calvin.reorderable.ReorderableColumn

/**
 * The look library: the looks shown on the capture screen, in this order. Drag to reorder, uncheck to hide, tap to
 * edit. The built-in looks cannot be edited, renamed or deleted, only duplicated and hidden.
 */
@Composable
internal fun LooksSettings(state: SettingsUiState, dispatch: SettingsDispatch) {
    val library = state.values.lookLibrary
    val looks = library.looks
    val activeId = library.resolve(state.values.activeLookId).id
    val files = rememberLookFiles(dispatch) { state.values.userLutProfiles }
    val haptics = LocalSettingsHaptics.current
    var adding by remember { mutableStateOf(false) }
    var renaming by remember { mutableStateOf<SavedLook?>(null) }
    var deleting by remember { mutableStateOf<SavedLook?>(null) }
    var readOnly by remember { mutableStateOf<SavedLook?>(null) }
    fun tag(slug: String) = SettingsTestTags.row("Looks", slug)

    SettingsPageContainer(testTag = SettingsTestTags.sectionRoot("Looks")) {
        SettingsGroup(
            description = "Looks on the capture screen, in this order. Drag to reorder, uncheck to hide, tap to edit. " +
                "Built-in looks can be duplicated, not edited."
        ) {
            ReorderableColumn(
                list = looks,
                onSettle = { from, to -> dispatch.invoke(MoveLook(from, to)) },
                onMove = { haptics.detent() }
            ) { index, look, isDragging ->
                key(look.id) {
                    ReorderableItem {
                        Surface(
                            color = if (isDragging) MaterialTheme.colorScheme.surfaceContainerHighest
                            else MaterialTheme.colorScheme.surfaceContainerLow,
                            shadowElevation = if (isDragging) 6.dp else 0.dp
                        ) {
                            Column {
                                if (index > 0) SettingDivider()
                                LookRow(
                                    look = look,
                                    inUse = look.id == activeId,
                                    canHide = !look.enabled || looks.count { it.enabled } > 1,
                                    missingLut = look.look.missingLutIds(state.values.userLutProfiles.map { it.id }).isNotEmpty(),
                                    dragHandle = {
                                        IconButton(onClick = {}, modifier = Modifier.draggableHandle().testTag(tag("reorder_${look.id}"))) {
                                            Icon(Icons.Rounded.DragHandle, contentDescription = "Reorder ${look.name}")
                                        }
                                    },
                                    onEnabledChange = { dispatch.invoke(SetLookEnabled(look.id, it)) },
                                    onOpen = {
                                        if (look.builtIn) readOnly = look
                                        else {
                                            dispatch.invoke(SelectLook(look.id))
                                            dispatch.invoke(OpenSection(SettingsSection.Rextone))
                                        }
                                    },
                                    actions = listOfNotNull(
                                        "Duplicate" to { dispatch.invoke(DuplicateLook(look.id)) },
                                        ("Rename" to { renaming = look }).takeUnless { look.builtIn },
                                        "Export" to { files.exportLook(look.name, look.look) },
                                        ("Delete" to { deleting = look }).takeUnless { look.builtIn }
                                    )
                                )
                            }
                        }
                    }
                }
            }
        }
        SettingsGroup {
            SettingsRow(title = "Add look", supportingText = "A new look starting from RAWR NTRL.",
                leadingIcon = Icons.Rounded.Add, testTag = tag("add"), onClick = { adding = true })
            SettingDivider()
            SettingsRow(title = "Import look", testTag = tag("import"), onClick = { files.import() })
        }
    }

    if (adding) LookNameDialog("New look", "", "Add", { adding = false }) {
        dispatch.invoke(AddLookToLibrary(it, BuiltInLooks.Ntrl.look))
    }
    renaming?.let { target ->
        LookNameDialog("Rename look", target.name, "Rename", { renaming = null }) { dispatch.invoke(RenameLook(target.id, it)) }
    }
    deleting?.let { target ->
        LookConfirmDialog("Delete ${target.name}?", "The look is removed from the list. Photos already taken keep their rendering.",
            "Delete", { deleting = null }) { dispatch.invoke(DeleteLook(target.id)) }
    }
    readOnly?.let { target ->
        LookConfirmDialog("${target.name} is built in",
            if (target.id == BuiltInLooks.RAWR_17U_ID)
                "RAWR NTRL that follows the light on the 17 Ultra. In strong daylight, photos come out brighter when the " +
                    "highlights have room, with lifted shadows, and a bright sky is kept better. At night and in dim rooms " +
                    "photos come out brighter too, with the lamps held down. In video it looks like RAWR NTRL. It needs Rawr AE with Matrix metering. Built-in looks cannot be edited; " +
                    "duplicate it to make your own copy."
            else "Built-in looks cannot be edited. Duplicate it to make your own copy.",
            "Duplicate", { readOnly = null }) { dispatch.invoke(DuplicateLook(target.id)) }
    }
}

@Composable
private fun LookRow(
    look: SavedLook,
    inUse: Boolean,
    canHide: Boolean,
    missingLut: Boolean,
    dragHandle: @Composable () -> Unit,
    onEnabledChange: (Boolean) -> Unit,
    onOpen: () -> Unit,
    actions: List<Pair<String, () -> Unit>>
) {
    Row(
        Modifier.fillMaxWidth().heightIn(min = SettingsRowMinHeight).testTag(SettingsTestTags.row("Looks", look.id)),
        verticalAlignment = Alignment.CenterVertically
    ) {
        dragHandle()
        Checkbox(
            checked = look.enabled,
            enabled = !look.enabled || canHide,
            onCheckedChange = onEnabledChange,
            modifier = Modifier.testTag(SettingsTestTags.row("Looks", "enable_${look.id}"))
        )
        Row(
            Modifier.weight(1f).testTag(SettingsTestTags.row("Looks", "open_${look.id}")).clickable(onClick = onOpen)
                .padding(vertical = SettingsRowVerticalPadding, horizontal = 8.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp)
        ) {
            Text(
                tr(look.name), style = MaterialTheme.typography.bodyLarge,
                color = if (look.enabled) MaterialTheme.colorScheme.onSurface
                else MaterialTheme.colorScheme.onSurface.copy(alpha = .5f)
            )
            if (look.look.filmOn) Icon(Icons.Rounded.Movie, contentDescription = "Film", modifier = Modifier.size(16.dp),
                tint = MaterialTheme.colorScheme.onSurfaceVariant)
            if (missingLut) Text(tr("Needs a LUT"), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.error,
                modifier = Modifier.testTag(SettingsTestTags.row("Looks", "missing_lut_${look.id}")))
            if (inUse) Text(tr("In use"), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.primary)
        }
        LookActionsMenu("Edit", actions)
    }
}

/** A dot with a label for screen readers: the look in use has changes that are not saved. */
@Composable
internal fun UnsavedMarker() {
    androidx.compose.foundation.layout.Box(
        Modifier.size(10.dp)
            .background(MaterialTheme.colorScheme.primary, androidx.compose.foundation.shape.CircleShape)
            .semantics { contentDescription = "Unsaved changes" }
            .testTag(SettingsTestTags.row("Looks", "unsaved_marker"))
    )
}
