package com.rawr.camera.settings.model

import android.content.Context
import android.content.SharedPreferences
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow

/**
 * Rawr 17U fork: Settings > Display & Control > Refocus a blurred picture. In PHOTO the 1x's autofocus is the camera's; when all of the
 * picture stays blurred the app looks for the focus itself (camera/FocusRescue.h). On by default; kept across launches.
 */
object FocusRescueSettings {
    private var prefs: SharedPreferences? = null
    private val flow = MutableStateFlow(true)
    val enabled: StateFlow<Boolean> = flow.asStateFlow()

    fun load(context: Context) {
        if (prefs != null) return
        val p = context.applicationContext.getSharedPreferences("rawr_focus_rescue", Context.MODE_PRIVATE)
        prefs = p
        flow.value = p.getBoolean("on", true)
    }

    fun set(on: Boolean) {
        flow.value = on
        prefs?.edit()?.putBoolean("on", on)?.apply()
    }
}
