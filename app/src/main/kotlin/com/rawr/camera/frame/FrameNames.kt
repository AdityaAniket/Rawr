package com.rawr.camera.frame

/** Rawr 17U fork: which photos get no frame, by their file name. */
internal object FrameNames {
    private val SET_SHOT = Regex("_BKT[^_.]+_\\d+")

    /**
     * A shot of a DRIVE BRACKET set ("..._BKT<time>_02", burst/BracketHdr.kt) or of a panorama. A Rexture photo taken
     * with Ed's Bracket is one finished photo, though it says _BKT too ("..._MF25_BKT5"): it gets its frame.
     */
    fun isMergeMaterial(name: String): Boolean = name.contains("_PANO") || SET_SHOT.containsMatchIn(name)

    private val TRAILS = Regex("(?m)^Star trails: (\\d+)(?: of \\d+)? frames? x (\\S+) s")
    private val ASTRO = Regex("(?m)^- Frames: (\\d+) x (\\S+) s$")

    /**
     * The shutter as the frame writes it for a photo made of many exposures, from the photo's own EXIF description:
     * "120x10s" (STAR TRAILS), "16x15s" (ASTRO). Null for every other photo: its own exposure time is the right one.
     */
    fun shutterOfMany(description: String): String? =
        (TRAILS.find(description) ?: ASTRO.find(description))?.let { "${it.groupValues[1]}x${it.groupValues[2]}s" }
}
