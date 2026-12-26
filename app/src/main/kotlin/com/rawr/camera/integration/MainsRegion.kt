package com.rawr.camera.integration

import android.content.Context
import android.telephony.TelephonyManager
import java.util.Locale

/**
 * Where the phone is now, as an ISO region code, for guessing the mains frequency (see mainsHzForRegion). Neither
 * source needs a permission and nothing leaves the phone: the country of the network the phone is on, else the
 * region of the time zone, else the language region (where the phone was set up, not necessarily where it is).
 */
internal object MainsRegion {
    fun current(context: Context): String {
        val telephony = context.getSystemService(Context.TELEPHONY_SERVICE) as? TelephonyManager
        telephony?.networkCountryIso?.takeIf { it.length == 2 }?.let { return it.uppercase(Locale.ROOT) }
        runCatching { android.icu.util.TimeZone.getRegion(java.util.TimeZone.getDefault().id) }.getOrNull()
            ?.takeIf { it.length == 2 && it != "ZZ" }?.let { return it }
        return Locale.getDefault().country
    }
}
