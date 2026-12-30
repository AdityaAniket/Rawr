package com.rawr.camera.model

import kotlin.math.ln

/**
 * Rawr 17U fork (Minh, Dec 27): where the zoom's window lies on the 17 Ultra's 1x in video that follows the zoom: from 2x to
 * the tele it moves to where the tele looks (native camera/LensHandover.h lensAim; the same numbers). Upright, as shares
 * of the picture at 1x: taps map back through it, and the focus box and the face boxes are drawn through it.
 */
data class LensAim(val zoom: Float, val x: Float = 0f, val y: Float = 0f) {
    fun toFrame(p: NormalizedPoint): NormalizedPoint =
        if (zoom <= 1.001f) p else NormalizedPoint(x = .5f + x + (p.x - .5f) / zoom, y = .5f + y + (p.y - .5f) / zoom)

    fun toScreen(p: NormalizedPoint): NormalizedPoint = if (zoom <= 1.001f) p else NormalizedPoint(x = screenX(p.x), y = screenY(p.y))

    fun screenX(v: Float): Float = if (zoom <= 1.001f) v else .5f + (v - .5f - x) * zoom
    fun screenY(v: Float): Float = if (zoom <= 1.001f) v else .5f + (v - .5f - y) * zoom

    companion object {
        private const val TELE = 75f / 23.4f
        private const val TRUE_TELE = 3.13f
        private const val RAW_LONG = 4096f
        private const val VIDEO_SHORT = 4096f * 9f / 16f

        /** [cameraId]: the lens's own; [follows]: video that follows the zoom, on the 17 Ultra. */
        fun of(cameraId: String, zoom: Float, follows: Boolean): LensAim {
            if (!follows || cameraId != "2" || zoom <= 2f) return LensAim(zoom)
            val u = minOf(1f, ln(zoom / 2f) / ln(TELE / 2f))
            val t = u * u * (3f - 2f * u)
            val shown = maxOf(1f, zoom * (1f + (TRUE_TELE / TELE - 1f) * t))
            // The RAW lies on its side: its down is the upright picture's left, its right the picture's down.
            return LensAim(shown, x = -66f / VIDEO_SHORT * t, y = -44f / RAW_LONG * t)
        }
    }
}
