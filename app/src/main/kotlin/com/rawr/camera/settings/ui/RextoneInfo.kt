package com.rawr.camera.settings.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.rawr.camera.i18n.tr
import com.rawr.camera.ui.CaptureColors
import com.rawr.camera.ui.LabelColor

/** What the look builder does, in the order it does it; each heading is followed by plain lines. */
private val INFO: List<Pair<String, List<String>>> = listOf(
    "How Rextone builds the picture" to listOf(
        "The tabs run left to right, and each feeds the next:",
        "1. Spatial: Local tone and Dehaze. They run after Exposure (the slider at the top of the Tonemap tab), which acts first on everything.",
        "2. Colour: the Scene limit, then the Equalizer, then Balance, Ranges and 4 ways.",
        "3. Curves: they work on scene light, in stops from mid-grey.",
        "4. Tonemap: exactly one at a time. It turns scene light into a picture the screen can show.",
        "5. Look LUT: an optional finished look on top.",
        "Changing the tonemap never changes Colour or Curves. They stay in front of it."
    ),
    "Curves tab or Custom curve?" to listOf(
        "Curves tab: a tweak before the tonemap, for contrast or a colour cast.",
        "Custom curve: it is your own tonemap. You draw the whole tone curve in screen brightness, and the other tonemaps don't run.",
        "If you use both, the Curves tab runs first. They stack, so don't add contrast in both."
    ),
    "Technical LUT" to listOf(
        "Pick what the LUT expects as its input, such as ARRI LogC3. The picture is converted to that automatically. " +
            "Leave the output on Display-ready unless the LUT outputs a log picture."
    ),
    "Film (photos)" to listOf(
        "Film renders the picture itself. It replaces Colour, Curves, the tonemap and the Look LUT. " +
            "Exposure, Local tone and Dehaze still run first."
    ),
    "A good order" to listOf(
        "Set Exposure and pick one tonemap first. Then add only what the picture needs:",
        "• Spatial for scenes with very bright and very dark parts.",
        "• Colour for colour changes.",
        "• Curves for contrast.",
        "• Look LUT for a finished look."
    )
)

@Composable
internal fun RextoneInfoDialog(onDismiss: () -> Unit) {
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(tr("About Rextone")) },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState()).testTag(SettingsTestTags.row("Rextone", "info_text")),
                verticalArrangement = Arrangement.spacedBy(6.dp)) {
                INFO.forEach { (heading, lines) ->
                    Text(tr(heading), color = CaptureColors.Accent, fontWeight = FontWeight.SemiBold, fontSize = 14.sp,
                        modifier = Modifier.padding(top = 8.dp))
                    lines.forEach { Text(tr(it), color = LabelColor, fontSize = 13.sp, lineHeight = 18.sp) }
                }
            }
        },
        confirmButton = { TextButton(onClick = onDismiss, modifier = Modifier.testTag(SettingsTestTags.row("Rextone", "info_close"))) { Text(tr("Close")) } }
    )
}
