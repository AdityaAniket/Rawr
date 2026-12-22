package com.rawr.camera.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.Image
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import com.rawr.camera.burst.BurstDrive
import com.rawr.camera.burst.CombineDrive
import com.rawr.camera.model.CaptureMode
import com.rawr.camera.model.CaptureUiState

/**
 * Rawr 17U fork: DRIVE on DOUBLE / DIPTYCH over the picture. DOUBLE: once the first photo is in, it shows as a ghost
 * (half see-through) while the second is framed. DIPTYCH: the parts of the frame left out are shaded - each photo
 * keeps the middle half along the long side, the first photo's half going first (top, held upright).
 * The ghost is the sensor's way up; it is turned to stand as the viewfinder does (as NIGHT STAR TRAILS' build-up).
 */
@Composable
internal fun CombineLayer(state: CaptureUiState, modifier: Modifier = Modifier) {
    val burstOn by BurstDrive.on.collectAsState()
    val kind by BurstDrive.combineKind.collectAsState()
    val run by CombineDrive.run.collectAsState()
    if (!burstOn || kind == 0 || state.captureMode != CaptureMode.Photo) return
    Box(modifier) {
        if (kind == CombineDrive.DIPTYCH) {
            Canvas(Modifier.fillMaxSize()) {
                val shade = Color.Black.copy(alpha = .6f)
                val quarter = size.height / 4f
                drawRect(shade, Offset.Zero, Size(size.width, quarter))
                drawRect(shade, Offset(0f, size.height - quarter), Size(size.width, quarter))
                // The kept half's edges.
                drawLine(Color.White.copy(alpha = .7f), Offset(0f, quarter), Offset(size.width, quarter), 2f)
                drawLine(Color.White.copy(alpha = .7f), Offset(0f, size.height - quarter), Offset(size.width, size.height - quarter), 2f)
            }
            return@Box
        }
        val r = run ?: return@Box
        val argb = r.ghost ?: return@Box
        if (r.ghostWidth <= 0 || r.ghostHeight <= 0 || argb.size < r.ghostWidth * r.ghostHeight) return@Box
        val image = remember(r.version, r.ghostWidth, r.ghostHeight) {
            runCatching {
                var bmp = android.graphics.Bitmap.createBitmap(argb, r.ghostWidth, r.ghostHeight, android.graphics.Bitmap.Config.ARGB_8888)
                if (bmp.width > bmp.height) bmp = android.graphics.Bitmap.createBitmap(bmp, 0, 0, bmp.width, bmp.height,
                    android.graphics.Matrix().apply { postRotate(90f) }, true)
                bmp.asImageBitmap()
            }.getOrNull()
        } ?: return@Box
        Image(image, contentDescription = null, modifier = Modifier.fillMaxSize().alpha(.45f), contentScale = ContentScale.Fit)
    }
}
