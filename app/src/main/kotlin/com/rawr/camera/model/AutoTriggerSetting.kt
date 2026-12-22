package com.rawr.camera.model

/**
 * Rawr 17U fork: AUTO TRIGGER's setting. The shutter fires by itself when the scene moves (MOTION) or the whole
 * frame flashes brighter (LIGHTNING), at one of three sensitivities. Native side: capture/single/AutoTrigger.cpp.
 */
enum class AutoTriggerSetting(val id: Int, val label: String, val nativeMode: Int, val sensitivity: Int) {
    Off(0, "Off", 0, 1),
    MotionLow(1, "Motion · Low", 1, 0),
    MotionMedium(2, "Motion · Medium", 1, 1),
    MotionHigh(3, "Motion · High", 1, 2),
    LightningLow(4, "Lightning · Low", 2, 0),
    LightningMedium(5, "Lightning · Medium", 2, 1),
    LightningHigh(6, "Lightning · High", 2, 2);

    fun next(): AutoTriggerSetting = entries[(ordinal + 1) % entries.size]

    /** The viewfinder badge while armed. */
    val badge: String
        get() = when (nativeMode) {
            1 -> "AUTO · MOTION"
            2 -> "AUTO · LIGHTNING"
            else -> ""
        }

    companion object {
        fun fromId(id: Int): AutoTriggerSetting = entries.firstOrNull { it.id == id } ?: Off
    }
}
