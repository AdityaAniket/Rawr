package com.rawr.camera.settings.ui

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.unit.dp
import com.rawr.camera.settings.architecture.*
import com.rawr.camera.settings.model.*
import com.rawr.camera.ui.CaptureColors
import com.rawr.camera.ui.CaptureText

/** The parts of the film simulation, in the order they are on the pills. */
internal val RextoneFilmParts: List<FilmSimSection> = listOf(
    FilmSimSection.Presets, FilmSimSection.Film, FilmSimSection.DirCouplers, FilmSimSection.Print, FilmSimSection.Filters,
    FilmSimSection.Diffusion, FilmSimSection.Grain, FilmSimSection.Halation, FilmSimSection.Scanner, FilmSimSection.Output
)

/**
 * The film simulation inside the Rextone panel: the same pages as the film settings, one part at a time. Rows that would
 * open another page are answered here (a part's detail page replaces the part, with a way back) so Rextone is not left.
 */
@Composable
internal fun RextoneFilmContent(
    state: SettingsUiState, dispatch: SettingsDispatch, part: FilmSimSection, detail: FilmSimDetail?,
    onPart: (FilmSimSection) -> Unit, onDetail: (FilmSimDetail?) -> Unit
) {
    val routed = SettingsDispatch { action ->
        when (action) {
            is OpenFilmSimDetail -> onDetail(action.detail)
            is OpenFilmSimSubPage -> { onDetail(null); onPart(action.section) }
            NavigateBack -> onDetail(null)
            else -> dispatch.invoke(action)
        }
    }
    Column(Modifier.fillMaxWidth()) {
        when {
            detail != null -> {
                Row(Modifier.fillMaxWidth().clickable { onDetail(null) }.padding(vertical = 10.dp).testTag(lookEditorTag("film_back")),
                    verticalAlignment = Alignment.CenterVertically) {
                    CaptureText("‹  ${detail.parent.title}", color = CaptureColors.Accent)
                }
                FilmSimDetailScreen(state, detail, routed)
            }
            part == FilmSimSection.Presets -> {
                val base = state.values.selectedFilmPreset()
                SettingsGroup(title = "Preset", description = "Analog film simulation as the look's rendering. With film on, the tonemap, grade and Look LUT do not run.") {
                    SettingsRow("Off", testTag = lookEditorTag("film_off"),
                        onClick = { dispatch.invoke(SetFilmSimEnabled(false)) },
                        trailing = { SelectedCheck(!state.values.filmOn()) })
                    if (state.values.isFilmPresetModified() && base != null) {
                        SettingsRow("Revert to ${base.name}", testTag = lookEditorTag("film_revert"), onClick = { dispatch.invoke(RevertFilmPreset) })
                    }
                    (FilmFactoryPresets.all + state.values.filmPresets).forEach { preset ->
                        SettingsRow(preset.name, testTag = lookEditorTag("film_preset_${preset.id}"),
                            onClick = {
                                dispatch.invoke(SelectFilmPreset(preset.id))
                                if (!state.values.filmOn()) dispatch.invoke(SetFilmSimEnabled(true))
                            },
                            trailing = { SelectedCheck(state.values.filmOn() && state.values.filmPresetId() == preset.id) })
                    }
                }
            }
            else -> FilmSimSubPageScreen(state, part, routed)
        }
    }
}
