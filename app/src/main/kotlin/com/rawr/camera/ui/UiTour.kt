package com.rawr.camera.ui

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.util.Log
import androidx.core.content.ContextCompat
import com.rawr.camera.architecture.CaptureAction
import com.rawr.camera.architecture.ToggleFilmSim
import com.rawr.camera.model.CaptureUiState
import com.rawr.camera.model.LensFilter
import com.rawr.camera.model.TeleOpticalZoom

/**
 * Rawr 17U fork, private test build only (MainActivity): a phone script (termux/rawr-tour.sh, as root) asks for a capture
 * screen or a panel, takes the screenshot, and asks for the next. The app opens them itself, so no tap depends on where a
 * key is. "start" keeps the screen, FILM and the lens filters; "end" puts them back.
 */
internal object UiTour {
    private const val ACTION = "com.rawr.camera.UI_TOUR"
    private const val PREFS = "rawr_ui_tour"

    /** Not exported: only this app and root / the system can send it. */
    fun register(context: Context, state: () -> CaptureUiState, dispatch: (CaptureAction) -> Unit, isz: IszVideoTest,
                 inFront: () -> Boolean, launch: (suspend () -> Unit) -> Unit): () -> Unit {
        val receiver = object : BroadcastReceiver() {
            override fun onReceive(c: Context, intent: Intent) {
                val step = intent.getStringExtra("step").orEmpty()
                // A second camera screen left behind in the task answered too, and both did the test (Dec 29).
                if (!inFront()) return
                if (step in listOf("isz", "iszphoto", "iszfocus") && !isz.status.startsWith("running"))
                    launch { when (step) { "iszphoto" -> isz.runPhotos(); "iszfocus" -> isz.runFocus(); else -> isz.run() } }
                val answer = if (step.startsWith("isz")) "ok ${isz.status}"
                    else runCatching { apply(context, state(), dispatch, step) }.getOrElse { "error ${it.message}" }
                Log.i("RawrUiTour", "UI_TOUR $step: $answer")
                if (isOrderedBroadcast) setResult(if (answer.startsWith("ok")) 1 else 2, answer, null)
            }
        }
        ContextCompat.registerReceiver(context, receiver, IntentFilter(ACTION), ContextCompat.RECEIVER_NOT_EXPORTED)
        return { runCatching { context.unregisterReceiver(receiver) } }
    }

    /** [step]: start, end, close, style0..style3, look, options, filter, tune, fn, film, nofilm, dgall, lenses. */
    fun apply(context: Context, state: CaptureUiState, dispatch: (CaptureAction) -> Unit, step: String): String {
        val prefs = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
        LensFilterStore.load(context)
        fun film(on: Boolean) { if (state.filmSimEnabled != on) dispatch(ToggleFilmSim) }
        when {
            step == "start" -> {
                // A tour that stopped halfway left its own start: that one is what goes back.
                if (!prefs.contains("style")) prefs.edit().putInt("style", DockLayout.style).putBoolean("film", state.filmSimEnabled)
                    .putStringSet("filters", LensFilterStore.saved.map { (k, f) -> "${f.name}|$k" }.toSet()).commit()
                close()
            }
            step == "end" -> {
                if (!prefs.contains("style")) return "error no start"
                close()
                DockLayout.setStyle(context, prefs.getInt("style", 0))
                LensFilterStore.set(context, prefs.getStringSet("filters", null).orEmpty()
                    .associate { it.substringAfter('|') to LensFilter.of(it.substringBefore('|')) })
                film(prefs.getBoolean("film", false))
                prefs.edit().clear().commit()
            }
            step == "close" -> close()
            step.startsWith("style") -> {
                close()
                DockLayout.setStyle(context, step.removePrefix("style").toIntOrNull()?.takeIf { it in 0..3 } ?: return "error $step")
            }
            step == "look" -> { close(); LookSheetState.open = true }
            step == "options" || step == "filter" || step == "tune" -> {
                close()
                DockLayout.sheetTune.value = step == "tune"
                DockLayout.sheetLens.value = step == "filter"
                DockLayout.sheet.value = true
            }
            step == "fn" -> { close(); DockLayout.fnOpen = true }
            step == "film" || step == "nofilm" -> { close(); film(step == "film") }
            step == "dgall" -> LensFilterStore.set(context, TeleOpticalZoom.visibleLenses(state.capabilities.lenses)
                .groupBy { it.barGroup }.filterValues { it.any(LensFilter.DgAll::holds) }.mapValues { LensFilter.DgAll })
            step != "lenses" -> return "error unknown step"
        }
        val lenses = TeleOpticalZoom.visibleLenses(state.capabilities.lenses)
        val shown = lensesInFilter(lenses, LensFilterStore.filters, state.selectedLensId)
        return "ok screen=${DockLayout.styleName} film=${if (state.filmSimEnabled) 1 else 0} lenses=${lenses.size} shown=${shown.size}"
    }

    private fun close() {
        LookSheetState.open = false
        // What the sheet holds stays as it was: while it fades out it would turn into the options (their FRAMES showed for
        // an instant, Paulo, Dec 29).
        DockLayout.sheet.value = false
        DockLayout.fnOpen = false
        DockLayout.topOpen = false
        DockTray.close()
        SliderBar.close()
    }
}
