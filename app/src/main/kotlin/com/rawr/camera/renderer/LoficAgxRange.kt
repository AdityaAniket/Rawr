package com.rawr.camera.renderer

import com.rawr.camera.settings.model.*

/** Per-DNG defaults for the built-in looks. Each manually adjusted endpoint stays independent. */
internal data class LoficAgxRange(val white: Float, val black: Float) {
    fun apply(preset: AgxPreset, controls: AgxValues): AgxValues {
        var result = controls
        fun setDefault(parameter: AgxParameter, value: Float) {
            if (controls.valueOf(parameter) == preset.defaults.valueOf(parameter))
                result = result.with(parameter, value)
        }
        setDefault(AgxParameter.WhiteEv, white)
        setDefault(AgxParameter.BlackEv, black)
        return AgxCatalog.sanitized(result, preset.defaults)
    }
}
