package com.rawr.camera.integration

import android.os.Handler
import android.os.HandlerThread
import android.os.Process

/**
 * Rawr 17U fork: one background thread for the capture screen's sensor listeners (light, flicker, ToF, gravity).
 * Registered without a handler they were delivered on the main thread, tens of times a second, even with the
 * viewfinder idle (about 12% of the main thread in a simpleperf profile, Dec 21). The listeners only store
 * values and publish to state flows / snapshot state, which are safe to write from here.
 */
object SensorThread {
    val handler: Handler by lazy {
        val thread = HandlerThread("RawrSensors", Process.THREAD_PRIORITY_DISPLAY).apply { start() }
        Handler(thread.looper)
    }
}
