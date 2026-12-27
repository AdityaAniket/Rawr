package com.rawr.camera.frame

/** Rawr 17U fork: which photos get no frame, by their file name. */
internal object FrameNames {
    private val SET_SHOT = Regex("_BKT[^_.]+_\\d+")

    /**
     * A shot of a DRIVE BRACKET set ("..._BKT<time>_02", burst/BracketHdr.kt) or of a panorama. A Rexture photo taken
     * with Ed's Bracket is one finished photo, though it says _BKT too ("..._MF25_BKT5"): it gets its frame.
     */
    fun isMergeMaterial(name: String): Boolean = name.contains("_PANO") || SET_SHOT.containsMatchIn(name)
}
