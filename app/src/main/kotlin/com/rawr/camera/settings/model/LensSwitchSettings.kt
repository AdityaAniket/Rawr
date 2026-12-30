package com.rawr.camera.settings.model

import android.content.Context
import android.content.SharedPreferences
import com.rawr.camera.model.DeviceSupport
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow

/**
 * Rawr 17U fork, from mikebilly's PR #21: how a lens switch runs on the 17 Ultra, Settings > Capture > Lens switch.
 * Kept across launches; the camera reads it at each switch and start (camera/logical/CameraZero.inl). Every other phone
 * is always Classic, and has no such setting.
 */
object LensSwitchSettings {
    enum class Mode(val id: Int, val label: String, val detail: String) {
        Classic(0, "Classic", "Closes the lens, then opens the next: the viewfinder stops for about 0.6 s"),
        Seamless(1, "Seamless", "0.6x, 1x and Tele (Normal, DCG / DSG, ISZ) share one camera, so the viewfinder and a recording go on through a switch. The other lenses still close and open"),
    }

    val available: Boolean = DeviceSupport.isXiaomi17Ultra
    private var prefs: SharedPreferences? = null
    private val modeFlow = MutableStateFlow(if (available) Mode.Seamless else Mode.Classic)
    val mode: StateFlow<Mode> = modeFlow.asStateFlow()

    fun load(context: Context) {
        if (prefs != null || !available) return
        val p = context.applicationContext.getSharedPreferences("rawr_lens_switch", Context.MODE_PRIVATE)
        prefs = p
        // 2 and 3 in the test builds of Dec 25: seamless too.
        modeFlow.value = if (p.getInt("mode", Mode.Seamless.id) == Mode.Classic.id) Mode.Classic else Mode.Seamless
    }

    fun set(mode: Mode) {
        if (!available) return
        modeFlow.value = mode
        prefs?.edit()?.putInt("mode", mode.id)?.apply()
    }
}
