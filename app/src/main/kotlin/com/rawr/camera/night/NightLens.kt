package com.rawr.camera.night

import com.rawr.camera.model.CaptureMode
import com.rawr.camera.model.CaptureUiState

/**
 * Rawr 17U fork (Paulo, Dec 29): the lens used in NIGHT is NIGHT's own. NIGHT is Photo underneath, so ASTRO's move to the 1x
 * took Photo's lens with it. While NIGHT is on nothing is written over Photo's lens (the last one of each mode is remembered,
 * CaptureViewModel), and leaving NIGHT for PHOTO, LONG or PANO goes back to it; VIDEO opens on its own, and Photo's comes
 * back when Photo does. [held] is kept across launches: closed in NIGHT, the app opens on Photo's lens.
 */
internal class NightLens(
    private val state: () -> CaptureUiState,
    /** NIGHT is on, LONG not. */
    private val sky: () -> Boolean,
    private val photoLens: () -> String?,
    private val rememberPhotoLens: (String) -> Unit,
    private val select: (String) -> Unit,
    private val readHeld: () -> Boolean,
    private val writeHeld: (Boolean) -> Unit
) {
    /** The lens in use is NIGHT's: it is not to be remembered as Photo's. */
    val held: Boolean get() = sky() || readHeld()

    /** After any change of mode or lens, once the tap that made it is through. */
    fun settle() {
        val now = state()
        val lens = now.selectedLensId
        if (now.captureMode != CaptureMode.Photo || now.capabilities.lenses.none { it.id == lens }) return
        when {
            sky() -> if (!readHeld()) writeHeld(true)
            readHeld() -> {
                val back = photoLens()?.takeIf { id -> now.capabilities.lenses.any { it.id == id } }
                writeHeld(false)
                if (back != null && back != lens) select(back)
            }
            photoLens() != lens -> rememberPhotoLens(lens)
        }
    }
}
