package com.rawr.camera.settings.model

import android.content.Context
import android.content.SharedPreferences
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow

/**
 * From Steve's Galaxy build. Settings > Display & Control > Zoomed focal length in EXIF: a JPEG's 35 mm equivalent counts the digital zoom, as the zoom
 * ruler does (encoding/jpeg/JpegExif.cpp). The lens's own focal length and the DNG keep theirs. On by default; kept across launches.
 */
object FocalExifSettings {
    private var prefs: SharedPreferences? = null
    private val flow = MutableStateFlow(true)
    val enabled: StateFlow<Boolean> = flow.asStateFlow()

    fun load(context: Context) {
        if (prefs != null) return
        val p = context.applicationContext.getSharedPreferences("rawr_focal_exif", Context.MODE_PRIVATE)
        prefs = p
        flow.value = p.getBoolean("zoomed", true)
    }

    fun set(on: Boolean) {
        flow.value = on
        prefs?.edit()?.putBoolean("zoomed", on)?.apply()
    }
}
