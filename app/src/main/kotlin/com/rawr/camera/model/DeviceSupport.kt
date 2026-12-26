package com.rawr.camera.model

/**
 * What only the Xiaomi 17 Ultra has: the LOFIC main camera, the multi-lens camera and the tele whose optics move from
 * 75 to 100 mm. Options for them are not shown on other phones. The idea and the list of tele options are from Steve's
 * Galaxy patch (v7.5, Telegram).
 */
object DeviceSupport {
    val isXiaomi17Ultra: Boolean = android.os.Build.DEVICE == "nezha"
}
