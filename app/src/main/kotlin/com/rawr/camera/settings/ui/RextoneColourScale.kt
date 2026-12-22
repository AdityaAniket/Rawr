package com.rawr.camera.settings.ui

import androidx.compose.ui.graphics.Color
import kotlin.math.cos
import kotlin.math.max
import kotlin.math.min
import kotlin.math.pow
import kotlin.math.sin

/**
 * Colours behind the Colour tab's sliders. The hue and chroma ramps follow darktable's colour balance rgb sliders
 * (colorbalancergb.c paint_hue_sliders / paint_chroma_slider): a colour at luminance 0.75 in Filmlight Yrg / Ych
 * (colorspaces_inline_conversions.h), brought to sRGB and normalised to its brightest channel. Ramps for the other
 * sliders (muted to vivid, dark to light, equalizer nodes) are ours.
 */
internal object RextoneColourScale {
    private const val WHITE_R = 0.21902143
    private const val WHITE_G = 0.54371398
    private const val STOPS = 13

    private fun linearRgb(c: Double, hueDeg: Double): DoubleArray {
        val h = Math.toRadians(hueDeg - 30.0)  // darktable's ANGLE_SHIFT
        val r = c * cos(h) + WHITE_R
        val g = c * sin(h) + WHITE_G
        val b = 1 - r - g
        // Filmlight RGB -> LMS (normalised), then back to luminance 0.75
        val l = 0.95 * r + 0.38 * g
        val m = 0.05 * r + 0.62 * g + 0.03 * b
        val s = 0.97 * b
        val den = 0.68990272 * l + 0.34832189 * m
        val a = if (den == 0.0) 0.0 else 0.75 / den
        val ll = l * a; val mm = m * a; val ss = s * a
        // CIE 2006 LMS -> XYZ D65, then darktable's route to the display: CAT16 D65 to D50, sRGB (D50) matrix.
        val x = 1.80794659 * ll - 1.29971660 * mm + 0.34785879 * ss
        val y = 0.61783960 * ll + 0.39595453 * mm - 0.04104687 * ss
        val z = -0.12546960 * ll + 0.20478038 * mm + 1.74274183 * ss
        val x5 = 1.01085433 * x + 0.0407086103 * y - 0.0341445825 * z
        val y5 = 0.00542814201 * x + 0.993581926 * y + 0.00115592039 * z
        val z5 = 0.000250722468 * x - 0.0114918759 * y + 0.767964947 * z
        return doubleArrayOf(
            3.1338561 * x5 - 1.6168667 * y5 - 0.4906146 * z5,
            -0.9787684 * x5 + 1.9161415 * y5 + 0.0334540 * z5,
            0.0719453 * x5 - 0.2289914 * y5 + 1.4052427 * z5
        )
    }

    /** The largest chroma up to [WHEEL_CHROMA] at each whole degree of hue whose colour has no negative sRGB channel. */
    private val gamutChroma: DoubleArray by lazy {
        DoubleArray(360) { deg ->
            if (linearRgb(WHEEL_CHROMA, deg.toDouble()).min() >= 0) WHEEL_CHROMA
            else {
                var lo = 0.0; var hi = WHEEL_CHROMA
                repeat(14) { val mid = (lo + hi) / 2; if (linearRgb(mid, deg.toDouble()).min() >= 0) lo = mid else hi = mid }
                lo
            }
        }
    }

    /** The chroma at the edge of the colour wheel (Ych chroma), 30 % on the sliders' scale. */
    const val WHEEL_CHROMA = 0.3

    private fun maxChroma(hueDeg: Double, limit: Double): Double =
        min(limit, gamutChroma[(((Math.round(hueDeg) % 360) + 360) % 360).toInt()])

    private fun encode(v: Double): Float {
        val u = v.coerceIn(0.0, 1.0)
        return (if (u <= 0.0031308) 12.92 * u else 1.055 * u.pow(1 / 2.4) - 0.055).toFloat()
    }

    /** The colour of chroma [c] (clipped to what sRGB holds) at conventional hue [hueDeg]. */
    fun ych(c: Double, hueDeg: Double): Color {
        val rgb = linearRgb(min(c, maxChroma(hueDeg, c)), hueDeg)
        val top = max(rgb.max(), 1e-9)
        return Color(encode(rgb[0] / top), encode(rgb[1] / top), encode(rgb[2] / top))
    }

    /** A disc colour: [c] is the Ych chroma, drawn softened like the slider colours. */
    fun disc(c: Double, hueDeg: Double): Color = soft(ych(c, hueDeg))

    /** Softened for use behind a slider: a guide, not a swatch. */
    private fun soft(c: Color): Color {
        val grey = (c.red + c.green + c.blue) / 3f
        val k = 0.8f
        return Color(grey + (c.red - grey) * k, grey + (c.green - grey) * k, grey + (c.blue - grey) * k)
    }

    /** The hue circle from [from] to [to] degrees at a chroma every hue holds (0.2, as darktable). */
    fun hueRamp(from: Double = 0.0, to: Double = 360.0): List<Color> =
        List(STOPS) { i -> soft(ych(0.2, from + (to - from) * i / (STOPS - 1))) }

    /** Chroma 0 to full at hue [hueDeg]: the chroma slider of darktable's four ways. */
    fun chromaRamp(hueDeg: Double): List<Color> =
        List(STOPS) { i -> soft(ych(i.toDouble() / (STOPS - 1), hueDeg)) }

    // ----- colour equalizer: nodes sit at angles of darktable's UCS hue plane -----

    /** (U, V) hue angle in degrees of darktable's UCS for a linear sRGB colour (colorequal.c: atan2(V, U) of the chromaticity). */
    private fun ucsHueDeg(r: Double, g: Double, b: Double): Double {
        val x = 0.4124564 * r + 0.3575761 * g + 0.1804375 * b
        val y = 0.2126729 * r + 0.7151522 * g + 0.0721750 * b
        val z = 0.0193339 * r + 0.1191920 * g + 0.9503041 * b
        val sum = x + y + z
        val cx = x / sum; val cy = y / sum
        var u = -0.783941002840055 * cx + 0.277512987809202 * cy + 0.153836578598858
        var v = 0.745273540913283 * cx - 0.205375866083878 * cy - 0.165478376301988
        val d = 0.318707282433486 * cx + 2.16743692732158 * cy + 0.291320554395942
        u /= d; v /= d
        val us = 1.39656225667 * u / (kotlin.math.abs(u) + 1.49217352929)
        val vs = 1.4513954287 * v / (kotlin.math.abs(v) + 1.52488637914)
        val uu = -1.124983854323892 * us - 0.980483721769325 * vs
        val vv = 1.86323315098672 * us + 1.971853092390862 * vs
        return Math.toDegrees(kotlin.math.atan2(vv, uu))
    }

    private fun lin(c: Float) = if (c <= 0.04045f) c / 12.92 else ((c + 0.055) / 1.055).pow(2.4)

    /** Fully saturated sRGB colours around the hue circle with their UCS hue angle, for finding the colour at an angle. */
    private val wheel: List<Pair<Double, Color>> by lazy {
        List(720) { i ->
            val c = Color.hsv(i * 0.5f, 1f, 1f)
            ucsHueDeg(lin(c.red), lin(c.green), lin(c.blue)) to c
        }
    }

    /** The sRGB colour whose UCS hue angle is [deg]. */
    fun colourAtUcsHue(deg: Double): Color {
        fun dist(a: Double): Double { val d = ((a - deg) % 360 + 540) % 360 - 180; return kotlin.math.abs(d) }
        return soft(wheel.minBy { dist(it.first) }.second)
    }

    /**
     * The hue slider of equalizer node [k] of 8: its colours from -180 to +180 degrees around the node. The node sits at
     * 45 k + 20 degrees plus the placement shift (colorequal.c _get_hue_node, ANGLE_SHIFT 20).
     */
    fun nodeHueRamp(k: Int, placementShift: Double): List<Color> =
        List(STOPS) { i -> colourAtUcsHue(k * 45.0 + 20.0 + placementShift + (i - 6) * 30.0) }
}
