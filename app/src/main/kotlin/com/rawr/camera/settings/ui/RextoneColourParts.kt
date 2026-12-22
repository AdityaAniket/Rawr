package com.rawr.camera.settings.ui

import com.rawr.camera.settings.model.LookControl
import com.rawr.camera.settings.model.LookSettings

/** The controls each view of the Colour tab holds, for its changed marker and its Reset. [sub] null is the whole part. */
internal object RextoneColourParts {
    private val rangeNames = Regex("Cb(Chroma|Saturation|Brilliance)(Shadows|Midtones|Highlights)")
    private val masks = setOf(
        LookControl.CbShadowsWeight, LookControl.CbHighlightsWeight, LookControl.CbMaskGreyFulcrum,
        LookControl.CbWhiteFulcrum, LookControl.CbGreyFulcrum
    )
    private val ways = listOf("Shadows", "Power", "Highlights", "Global")  // by ColorWayRows index
    private val rangeKinds = listOf("Chroma", "Saturation", "Brilliance")
    private val eqKinds = listOf("Hue", "Sat", "Bright")
    private val eqNode = Regex("Eq(Hue|Sat|Bright)(Red|Orange|Yellow|Green|Cyan|Blue|Lavender|Magenta)")

    private fun controls(part: ColourPart, sub: Int?): Set<LookControl> = LookControl.entries.filterTo(HashSet()) { c ->
        val n = c.name
        when (part) {
            ColourPart.Balance -> c == LookControl.CbHueShift || c == LookControl.CbContrast
            ColourPart.Ranges -> when {
                sub == null -> rangeNames.matches(n) || c in masks
                sub == 3 -> c in masks
                else -> rangeNames.matches(n) && n.startsWith("Cb" + rangeKinds[sub])
            }
            ColourPart.Ways -> {
                val way = Regex("Cb(Global|Shadows|Highlights|Power)(Luminance|Chroma|Hue)").matchEntire(n)
                way != null && (sub == null || way.groupValues[1] == ways[sub])
            }
            ColourPart.Equalizer -> when {
                sub == null -> n.startsWith("Eq")
                sub == 3 -> c == LookControl.EqNodePlacement || c == LookControl.EqHueSmoothing || c == LookControl.EqWhiteLevel
                else -> eqNode.matchEntire(n)?.groupValues?.get(1) == eqKinds[sub]
            }
            ColourPart.Limit -> n.startsWith("Limit")
        }
    }

    private fun LookSettings.balanceFieldsChanged() = vibrance != 0f || chroma != 0f || saturation != 0f || brilliance != 0f

    fun changed(look: LookSettings, part: ColourPart, sub: Int? = null): Boolean =
        look.params.keys.any { it in controls(part, sub) } || (part == ColourPart.Balance && look.balanceFieldsChanged())
}
