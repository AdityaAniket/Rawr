package com.rawr.camera.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.rawr.camera.i18n.tr

/** Rawr 17U fork: AUTO TRIGGER's badge on the viewfinder while it is armed (null = not armed). */
internal object AutoTriggerBadgeState {
    var label by mutableStateOf<String?>(null)
    var shots by mutableStateOf(0)
}

@Composable
internal fun AutoTriggerBadge(modifier: Modifier) {
    val label = AutoTriggerBadgeState.label ?: return
    val shots = AutoTriggerBadgeState.shots
    Box(modifier) {
        Text(
            if (shots > 0) "${tr(label)} · $shots" else tr(label),
            color = Color.White,
            fontFamily = CaptureMono,
            fontSize = 11.sp,
            fontWeight = FontWeight.SemiBold,
            style = ViewfinderTextStyle,
            modifier = Modifier
                .align(Alignment.BottomCenter)
                .padding(bottom = 12.dp)
                .clip(RoundedCornerShape(6.dp))
                .background(CaptureColors.Accent.copy(alpha = .75f))
                // A tap on the badge turns AUTO TRIGGER off.
                .clickable { AutoTriggerControl.onSet(0) }
                .padding(horizontal = 8.dp, vertical = 3.dp)
        )
    }
}
