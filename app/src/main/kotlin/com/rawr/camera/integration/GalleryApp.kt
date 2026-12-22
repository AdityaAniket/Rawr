package com.rawr.camera.integration

import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager

/**
 * Rawr 17U fork: the app the gallery button opens photos in (Settings > Display & Control > Gallery app), as GCam
 * offers. Automatic is the app Android uses for photos (its default, or the only one). Asked for by Paulo after
 * Konstantin G. (Telegram, Dec 18) found the button always going to Google Photos.
 */
object GalleryApp {
    private const val PREFS = "rawr_gallery"
    private const val KEY = "package"

    /** The chosen app's package, or "" for Automatic. */
    fun chosen(context: Context): String =
        context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).getString(KEY, "").orEmpty()

    fun choose(context: Context, packageName: String) {
        context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().putString(KEY, packageName).apply()
    }

    /**
     * Gallery apps, as (package, name), by name: the ones that call themselves a gallery (CATEGORY_APP_GALLERY: Xiaomi's,
     * Google Photos) or take REVIEW. Any app that merely opens an image (Dropbox, Termux, editors) is left out: Paulo,
     * Dec 18, the list of every VIEW handler showed those and missed Xiaomi's gallery, which takes VIEW only for
     * content:// photos.
     */
    fun installed(context: Context): List<Pair<String, String>> {
        val photo = android.net.Uri.parse("content://media/external/images/media/1")
        val asks = listOf(
            Intent.makeMainSelectorActivity(Intent.ACTION_MAIN, Intent.CATEGORY_APP_GALLERY),
            Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_APP_GALLERY),
            Intent(android.provider.MediaStore.ACTION_REVIEW).setDataAndType(photo, "image/jpeg")
        )
        return apps(context, asks)
    }

    /** Every other app that opens a photo (viewers, but also editors, cloud and file apps), by name. */
    fun others(context: Context): List<Pair<String, String>> {
        val photo = android.net.Uri.parse("content://media/external/images/media/1")
        val asks = listOf(
            Intent(Intent.ACTION_VIEW).setDataAndType(photo, "image/jpeg"),
            Intent(Intent.ACTION_VIEW).setType("image/jpeg")
        )
        val galleries = installed(context).map { it.first }.toSet()
        return apps(context, asks).filter { it.first !in galleries }
    }

    /** Marks where the other apps start in Settings' list; picking it changes nothing. */
    const val OTHERS = "#others"

    private fun apps(context: Context, asks: List<Intent>): List<Pair<String, String>> {
        val pm = context.packageManager
        return asks.flatMap { ask -> runCatching { pm.queryIntentActivities(ask, 0) }.getOrDefault(emptyList()) }
            .map { it.activityInfo.packageName to it.activityInfo.applicationInfo.loadLabel(pm).toString() }
            .filter { it.first != context.packageName }
            .distinctBy { it.first }
            .sortedBy { it.second.lowercase() }
    }

    /** The package the gallery button sends a photo to, or null for Android's chooser. */
    fun target(context: Context, view: Intent): String? {
        val pick = chosen(context)
        if (pick.isNotEmpty() && runCatching { context.packageManager.getApplicationInfo(pick, 0) }.isSuccess) return pick
        return runCatching {
            context.packageManager.resolveActivity(view, PackageManager.MATCH_DEFAULT_ONLY)?.activityInfo?.packageName
        }.getOrNull()?.takeIf { it != "android" }
    }
}
