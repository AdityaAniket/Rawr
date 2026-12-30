package com.rawr.camera.model

/**
 * Rawr 17U fork (Paulo, Dec 28: resting on 1.0x picked the 0.6x lens, cropped): each lens holds the zoom a little under its own, and a
 * zoom let go just under a lens's own goes to it.
 */
object ZoomHold {
    /** About 4.5% under: it still reads "1.0x". */
    const val SHARE = 0.955

    /** The lens in use, at [base], keeps a zoom of [zoom]. */
    fun holds(base: Double, zoom: Double): Boolean = zoom < base && zoom >= base * SHARE

    /** Where a zoom let go at [zoom] settles: the lens zoom of [bases] just over it; null: it stays. */
    fun settle(zoom: Double, bases: List<Double>): Double? =
        bases.filter { zoom < it * 0.99999 && zoom >= it * SHARE }.minOrNull()
}
