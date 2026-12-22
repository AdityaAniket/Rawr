package com.rawr.camera.settings.model

import java.util.Locale

/**
 * The look as the text stamped into a capture's JPEG / DNG description: each stage that ran, with the values that
 * differ from their defaults. The still pipeline prints it under "Look parameters"; [stage] is the part that still
 * runs when film replaces the tonemap and grade.
 */
internal object LookDescription {
    private fun n(v: Float, decimals: Int = 2) = String.format(Locale.US, "%.${decimals}f", v)
    private fun signed(v: Float, decimals: Int = 1) = String.format(Locale.US, "%+.${decimals}f", v)

    private fun words(name: String) =
        name.replace(Regex("([a-z0-9])([A-Z])"), "$1 $2").lowercase().replaceFirstChar { it.uppercase() }

    /** "Prefix Foo Bar" -> "Foo bar" for a control named PrefixFooBar. */
    private fun controlName(c: LookControl, prefix: String) = words(c.name.removePrefix(prefix)).let {
        it.replaceFirstChar { ch -> ch.uppercase() }
    }

    private fun changed(look: LookSettings, prefix: String): List<LookControl> =
        LookControl.entries.filter { it.name.startsWith(prefix) && look[it] != it.default }

    private fun value(look: LookSettings, c: LookControl): String {
        val v = look[c]
        val choices = c.choices
        return when {
            choices != null -> choices.getOrElse(v.toInt()) { n(v) }
            else -> n(v)
        }
    }

    private fun lines(look: LookSettings, prefix: String, labelPrefix: String = prefix): List<String> =
        changed(look, prefix).map { "- ${controlName(it, labelPrefix)}: ${value(look, it)}" }

    /** Local tone and Dehaze: they run before the film as well as before the tonemap. */
    fun stage(look: LookSettings): String = buildString {
        append("Local tone: ")
        if (!look.localToneOn) append("off\n") else {
            append(if (look.localToneAuto) "automatic, range ${n(look.localToneTarget, 1)} stops" else "fixed strength")
            append(", shadows ${signed(look.localToneShadows)}, highlights ${signed(look.localToneHighlights)}")
            append(", local contrast ${signed(look.localToneDetail)}\n")
        }
        append("Dehaze: ")
        append(if (look.dehazeOn) "strength ${n(look.dehaze * 100f, 0)} %, distance ${n(look.dehazeDistance)}\n" else "off\n")
    }

    fun full(look: LookSettings, lutName: (String) -> String?): String = buildString {
        append(stage(look))
        append("Tonemap: ").append(look.tonemap.label)
        when (look.tonemap) {
            LookTonemap.Sigmoid -> {
                append(" (contrast ${n(look.sigmoidContrast)}, skew ${n(look.sigmoidSkew)})\n")
                lines(look, "Sigmoid").forEach { append(it).append('\n') }
            }
            LookTonemap.Filmic -> {
                append(" (white ${n(look.filmicWhite)} EV, black ${n(look.filmicBlack)} EV, contrast ${n(look.filmicContrast)}, ")
                append("latitude ${n(look.filmicLatitude)} %)\n")
                lines(look, "Filmic").forEach { append(it).append('\n') }
            }
            LookTonemap.CustomCurve -> {
                val preserve = listOf("none", "luminance", "max RGB", "average RGB", "sum RGB", "norm RGB", "basic power")
                append(" (preserve colours: ${preserve.getOrElse(look.curvePreserve) { "?" }}, ")
                append(if (look.baseCurve.isEmpty()) "neutral curve)\n"
                       else "${look.baseCurve.size} nodes: " + look.baseCurve.joinToString(" ") { "(${n(it.x)}, ${n(it.y)})" } + ")\n")
            }
            LookTonemap.ProfileCurve -> {
                append(" (exposure ${signed(look[LookControl.ProfileExposure], 2)} EV, shadows ${n(look[LookControl.ProfileShadows], 1)})\n")
            }
            LookTonemap.AgX -> {
                val agx = look.agx
                append(if (agx != null) " (${agx.preset.label})\n" else "\n")
                if (agx != null) AgxCatalog.all.forEach { spec ->
                    val v = agx.values.valueOf(spec.parameter)
                    if (v != agx.preset.defaults.valueOf(spec.parameter)) append("- ${spec.longLabel}: ${spec.format(v)}\n")
                }
            }
            LookTonemap.TechnicalLut -> append(" (${look.technicalLutId?.let(lutName) ?: "none"})\n")
            LookTonemap.Ntrl -> append('\n')
        }
        append("Colour balance rgb: ")
        val cb = listOf("Chroma" to look.chroma, "Vibrance" to look.vibrance, "Saturation" to look.saturation, "Brilliance" to look.brilliance)
            .filter { it.second != 0f }.map { "- ${it.first}: ${signed(it.second)} %" } + lines(look, "Cb")
        if (cb.isEmpty()) append("default\n") else append('\n').append(cb.joinToString("\n")).append('\n')
        append("Colour equalizer: ")
        val eq = lines(look, "Eq")
        if (eq.isEmpty()) append("default\n") else append('\n').append(eq.joinToString("\n")).append('\n')
        append("Scene colour limit: ")
        append(if (look[LookControl.LimitOn] >= 0.5f)
            "on, gamut compression ${n(look[LookControl.LimitGamut])}, clip negative RGB ${if (look[LookControl.LimitClip] >= 0.5f) "on" else "off"}\n"
        else "off\n")
        append("Grading curves: ")
        val edited = listOf("luminance", "red", "green", "blue").filterIndexed { i, _ -> look.curves.channel(i).any { it.x != it.y } }
        append(if (edited.isEmpty()) "none\n" else edited.joinToString(", ") + " edited\n")
        append("Look LUT: ")
        append(look.lookLutId?.let { "${lutName(it) ?: "missing"}, strength ${n(look.lookLutStrength * 100f, 0)} %\n" } ?: "none\n")
    }
}
