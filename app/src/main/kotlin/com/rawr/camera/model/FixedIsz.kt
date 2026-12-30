package com.rawr.camera.model

/**
 * Rawr 17U fork (Paulo, Dec 28): on the 17 Ultra the two in-sensor zoom lenses are fixed buttons beside 1x and Tele, named by the
 * zoom they show: "2x ISZ", and "8.6x ISZ" with the tele's optics always at 100 mm. The names, and the 100 mm, are those of
 * the buttons in Steve's patch v70; there they are a digital zoom that uses the sensor mode when it can, here the lens itself.
 */
object FixedIsz {
    internal var on: Boolean = DeviceSupport.isXiaomi17Ultra
    private const val ONE = "1x ISZ"
    private const val TELE = "Tele ISZ"

    /** The tele's other in-sensor zoom, in the Tele's group: its optics move, 75 to 100 mm = 6.4x to 8.6x (Paulo, Dec 28). */
    const val MOVING = "Tele ISZ Zoom"
    fun isMoving(lensId: String?): Boolean = on && lensId == MOVING

    /** The plain lens a fixed button's in-sensor zoom is taken from. */
    fun parent(lensId: String?): String? = if (!isOne(lensId)) null else if (lensId == ONE) "1x Normal" else "Tele Normal"

    fun isOne(lensId: String?): Boolean = on && (lensId == ONE || lensId == TELE)

    /** The lens's zoom against the 1x; null on every other lens. */
    fun zoom(lensId: String?): Double? = if (!isOne(lensId)) null else if (lensId == ONE) 2.0 else 2.0 * TeleOpticalZoom.MAX_MM / 23.4

    fun label(name: String): String = when {
        isMoving(name) -> "6.4x ISZ"
        !isOne(name) -> name
        else -> if (name == ONE) "2x ISZ" else "8.6x ISZ"
    }

    /** The lens as the capture screen has it: its own button, and the name by its zoom. */
    fun of(lens: LensCapability): LensCapability = when {
        isOne(lens.id) -> lens.copy(displayName = label(lens.id), ownButton = true)
        isMoving(lens.id) -> lens.copy(displayName = label(lens.id))
        else -> lens
    }
}
