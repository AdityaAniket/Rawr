package com.rawr.camera.ui

import android.content.Context
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.drawBehind
import androidx.compose.foundation.background
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.luminance
import androidx.compose.ui.unit.dp

/**
 * Rawr 17U fork: the "dock" capture layout (Settings > Display & Control > New capture layout, in testing; mock-ups
 * of Dec 6). Every control is the same cell: a small label over a value, hairlines between cells, no fills; what is
 * selected or being set is white with a dot, the rest grey; the theme colour is left to recording and warnings.
 * Phase 1: the look of the lens line and the value cells, and the top bar as a row of option cells under the values
 * (no bar above the picture; the time code over the picture while recording). Off: the layout as before.
 */
object DockLayout {
    private const val PREFS = "rawr_dock_layout"
    private const val KEY = "on"

    // On by default since Dec 6 (Paulo); off brings back the previous capture screen.
    private val state = mutableStateOf(true)
    val on: Boolean get() = state.value

    // The options row is on screen (CaptureLayout): a value's tape opens in it, and the lens line stays.
    private val rowState = mutableStateOf(false)
    var rowActive: Boolean
        get() = rowState.value
        set(value) { rowState.value = value }

    // The dock in the panel beside the picture (phone held sideways without "Keep the bottom layout"; mock-up G2):
    // the fixed options along the picture's top edge, the panel in the dock's style, Fn / tapes / trays / sheets
    // along the picture's foot as the phone is held.
    private val sideState = mutableStateOf(false)
    var side: Boolean
        get() = sideState.value
        set(value) { sideState.value = value }

    /** The dock's rules for where things open apply: the row above the picture, or the panel beside it. */
    val active: Boolean get() = rowState.value || sideState.value

    // Full screen: the status bar's clock and icons are hidden on the capture screen (their strip stays, around the
    // front camera's hole).
    private val fullState = mutableStateOf(true)  // on by default (Paulo, Dec 8)
    val fullscreen: Boolean get() = fullState.value

    fun setFullscreen(context: Context, value: Boolean) {
        fullState.value = value
        context.applicationContext.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().putBoolean("fullscreen", value).apply()
    }

    // Rawr 17U fork, three capture screens (Paulo, Dec 8; idea from iG0Lka_ru on Rawr Discussion (Telegram)): Studio (the dock as
    // it is), Minimal (the dock with the values in one slim line, the row above the picture in a drawer pulled down
    // from its handle, and a footer without the values the line already shows) and Classic (the screen before the
    // dock). Studio and Minimal are the dock (on); Classic and Original (Ed's own screen) are off.
    private val minimalState = mutableStateOf(false)
    val minimal: Boolean get() = state.value && minimalState.value

    /**
     * The controls layout the capture screen uses. Studio and Minimal are built on Compact: Classic's own choice
     * (Classic or Compact, Settings > Layout under Classic) only applies to Classic. Before, Classic kept from Original
     * left Studio and Minimal showing the Original screen (iG0Lka_ru on Telegram, Dec 8, with a video).
     */
    fun effectiveLayout(chosen: com.rawr.camera.model.CaptureControlLayout): com.rawr.camera.model.CaptureControlLayout =
        if (state.value) com.rawr.camera.model.CaptureControlLayout.Compact else chosen

    // Ed's capture elements UI (#188, Dec 9) is Original; the screen called Original before it (Ed's Classic/Compact
    // controls with this fork's additions) is Classic (Paulo, Dec 9). Those who had it keep it on updating.
    private val edUiState = mutableStateOf(false)
    /** Original: Ed's own capture screen (CaptureLayout.kt), as he ships it. */
    val edUi: Boolean get() = !state.value && edUiState.value

    /** 0 Studio, 1 Minimal, 2 Classic, 3 Original. */
    val style: Int get() = if (state.value) (if (minimalState.value) 1 else 0) else if (edUiState.value) 3 else 2

    /** Tests: a capture screen chosen without preferences (0 Studio, 1 Minimal, 2 Classic, 3 Original), first start done. */
    internal fun useForTests(style: Int) {
        state.value = style < 2
        minimalState.value = style == 1
        edUiState.value = style == 3
        setupState.value = true
        topOpen = false
    }

    val styleName: String get() = when (style) { 0 -> "Studio"; 1 -> "Minimal"; 2 -> "Classic"; else -> "Original" }

    fun setStyle(context: Context, value: Int) {
        minimalState.value = value == 1
        edUiState.value = value == 3
        context.applicationContext.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit()
            .putBoolean("minimal", value == 1).putBoolean("ed_ui", value == 3).apply()
        set(context, value < 2)
        topOpen = false
    }

    // Minimal: the row above the picture is out of sight until pulled down from its handle (a swipe down on the
    // picture's top third stays the viewfinder top sheet's).
    private val topOpenState = mutableStateOf(false)
    var topOpen: Boolean
        get() = topOpenState.value
        set(value) { topOpenState.value = value }

    // The row above the picture takes no room (CaptureLayout): the controls under the picture spread over the room.
    private val spreadState = mutableStateOf(false)
    var spreadControls: Boolean
        get() = spreadState.value
        set(value) { spreadState.value = value }

    /** Minimal with the phone upright (or the bottom layout kept): the values in one slim line. */
    val slimValues: Boolean get() = minimal && !PanelPlace.sideways && !PanelPlace.keptLandscape

    /** The values row's height: one slim line in Minimal, the tiles otherwise. */
    val valuesRowHeight: androidx.compose.ui.unit.Dp get() = if (slimValues) 26.dp else CaptureDimens.QuickRowHeight

    fun load(context: Context) {
        val prefs = context.applicationContext.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
        state.value = prefs.getBoolean(KEY, true)
        minimalState.value = prefs.getBoolean("minimal", false)
        edUiState.value = prefs.getBoolean("ed_ui", false)
        reliefState.value = prefs.getBoolean("relief", true)
        backingState.value = prefs.getFloat("backing", BACKING_DEFAULT)
        buttonsState.value = prefs.getFloat("buttons", 1f).coerceIn(0f, 1f)
        fullState.value = prefs.getBoolean("fullscreen", true)
        setupState.value = prefs.getBoolean("setup_done", false)
        prefs.getStringSet("pins_photo", null)?.let { photoPins.value = withoutGoneKeys(it) }
        // MEM (Dec 8) joined the row above the picture after some had saved their pins: it starts there once.
        if (!prefs.getBoolean("mem_pinned_once", false)) {
            photoPins.value = photoPins.value + "mem"
            prefs.edit().putBoolean("mem_pinned_once", true).putStringSet("pins_photo", photoPins.value).apply()
        }
        // DRIVE (Dec 13) joined the row above the picture the same way: it starts there once.
        if (!prefs.getBoolean("drive_pinned_once", false)) {
            photoPins.value = photoPins.value + "drive"
            prefs.edit().putBoolean("drive_pinned_once", true).putStringSet("pins_photo", photoPins.value).apply()
        }
        // METER (Dec 25, asked for by iG0Lka) joined it the same way: it starts there once.
        if (!prefs.getBoolean("meter_pinned_once", false)) {
            photoPins.value = photoPins.value + "meter"
            prefs.edit().putBoolean("meter_pinned_once", true).putStringSet("pins_photo", photoPins.value).apply()
        }
        prefs.getStringSet("pins_video", null)?.let { videoPins.value = withoutGoneKeys(it) }
        // FILM (Dec 13) joined video's row above the picture the same way: it starts there once (at the row's end:
        // a cell not in the saved order goes last).
        if (!prefs.getBoolean("film_video_pinned_once", false)) {
            videoPins.value = videoPins.value + "film"
            prefs.edit().putBoolean("film_video_pinned_once", true).putStringSet("pins_video", videoPins.value).apply()
        }
        loadCustom(context)
    }

    /** The Fn capsule carries the LOOK key (relief keys, not turned); otherwise LOOK is a key in the option rows. */
    val fnShowsLook: Boolean get() = relief && !PanelPlace.keptLandscape && !PanelPlace.sideways

    /** Relief keys with the phone turned: the look's name sits under the Fn disc as held (Paulo, Dec 8, option A). */
    val lookUnderFn: Boolean get() = relief && (PanelPlace.keptLandscape || PanelPlace.sideways)

    // First start (FirstRunChooser): the choice of capture screen and colour, shown once - also to those updating
    // from a version without it (Paulo, Dec 8).
    private val setupState = mutableStateOf(true)
    val setupDone: Boolean get() = setupState.value

    fun finishSetup(context: Context) {
        setupState.value = true
        context.applicationContext.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().putBoolean("setup_done", true).apply()
    }

    fun set(context: Context, value: Boolean) {
        state.value = value
        context.applicationContext.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().putBoolean(KEY, value).apply()
    }

    // Fn (beside the shutter): the options that are not in the bar above the picture, in a row over its foot.
    private val fnState = mutableStateOf(false)
    var fnOpen: Boolean
        get() = fnState.value
        set(value) { fnState.value = value }

    /** The VIEW sheet (ViewfinderQuickPanel) is open. The capture viewfinder keeps it. */
    val sheet = mutableStateOf(false)

    /** What is in the sheet's place: the strip a swipe up on the picture opens (TuneStrip.kt), not VIEW. */
    val sheetTune = mutableStateOf(false)

    /** Likewise the lens filter, a swipe down on the rest of the picture (LensFilterPanel.kt). */
    val sheetLens = mutableStateOf(false)

    /** The Fn row shows: the VIEW sheet takes its place while open (Paulo, Dec 25: three rows of keys over the picture). */
    val fnRow: Boolean get() = fnState.value && (!sheet.value || editState.value)

    /**
     * An option has a key of its own on this screen (METER), in either row: the VIEW sheet then leaves it out, so that it
     * is in one place only (Paulo, Dec 25). Hidden with EDIT, it goes back to the sheet.
     */
    fun hasKey(id: String, video: Boolean, night: Boolean): Boolean =
        active && (id != "meter" || (!video && !night)) && !isHidden(modeKey(video, night), id)

    // STAB cell: the gyro stabilisation mode it last set (-1: not touched, the saved one stands), so the capture
    // screen follows it at once (CaptureLayout's StabilizerEffect otherwise reads the saved mode on resume only).
    private val stabState = mutableStateOf(-1)
    var stabMode: Int
        get() = stabState.value
        set(value) { stabState.value = value }

    // What opens over the picture's foot is one at a time: a tape, a tray (FORMAT, CODEC, variants), the LOOK / FILM
    // sheet, the VIEW sheet. The one opened last claims the place and the others close (they stacked over one another).
    // The Fn row is not one of them: VIEW opens from it and takes its place (fnRow).
    private val focusState = mutableStateOf("")
    val focus: String get() = focusState.value
    fun claim(owner: String) { if (state.value) focusState.value = owner }

    // EDIT (in the Fn row): a tap on a cell moves it between the row above the picture and the Fn row.
    private val editState = mutableStateOf(false)
    var editing: Boolean
        get() = editState.value
        set(value) { editState.value = value }

    // The fixed options (the row above the picture), per mode; kept across launches.
    private val photoDefault = setOf("format", "drive", "timer", "flash", "film", "multif", "mem", "meter")
    // FILM in the row above the picture in video too, at its right end (Paulo, Dec 13; it was in the Fn row).
    private val videoDefault = setOf("aspect", "res", "fps", "log", "codec", "stab", "film")
    private val photoPins = mutableStateOf(photoDefault)
    private val videoPins = mutableStateOf(videoDefault)

    // Keys that are gone: PEAKING and SCOPE are only in the VIEW sheet (Paulo, Dec 26). With them the Fn row had eight or
    // nine keys, their values cut short. DG is in the lens filter a swipe down opens (Paulo, Dec 28). Out of the saved pins too, or an empty row above the picture would keep its room.
    private val GoneKeys = setOf("peaking", "scope", "dg")
    internal fun withoutGoneKeys(saved: Set<String>): Set<String> = saved - GoneKeys

    fun isPinned(video: Boolean, id: String): Boolean = id in (if (video) videoPins.value else photoPins.value)

    fun togglePin(context: Context, video: Boolean, id: String) {
        val pins = if (video) videoPins else photoPins
        pins.value = if (id in pins.value) pins.value - id else pins.value + id
        context.applicationContext.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit()
            .putStringSet(if (video) "pins_video" else "pins_photo", pins.value).apply()
    }

    // Customised viewfinder (Paulo, Dec 7, mock-up A): with EDIT on, every cell of the option rows, the values and
    // the lenses shows a "-" to hide it (a "+" brings it back) and a long press drags it along its row. Kept per
    // mode: photo, video and NIGHT. The shutter, the modes, Fn, EDIT and SETUP never hide.
    /**
     * Every option of the row above the picture is hidden (EDIT's "-"): the row takes no room then, so no empty band
     * is left above the picture (reported by iG0Lka_ru on Rawr Discussion (Telegram), Dec 8). While EDIT is on it stays, to bring them back.
     */
    fun topRowEmpty(video: Boolean, night: Boolean): Boolean {
        if (editing) return false
        val mode = modeKey(video, night)
        return (if (video) videoPins.value else photoPins.value).all { id ->
            isHidden(mode, id) || (id == "front" && !com.rawr.camera.video.FrontPip.buttonEnabled) ||
                (id == "look" && (fnShowsLook || lookUnderFn))
        }
    }

    fun modeKey(video: Boolean, night: Boolean): String = if (video) "video" else if (night) "night" else "photo"

    private val hiddenState = mutableStateOf<Map<String, Set<String>>>(emptyMap())
    private val orderState = mutableStateOf<Map<String, List<String>>>(emptyMap())

    // Hidden until shown with EDIT (Paulo, Dec 8): the Multi-lens camera, just for fun.
    private val DefaultHidden = mapOf("photo" to setOf("multi"), "night" to setOf("multi"))

    private fun hiddenIn(mode: String): Set<String> = hiddenState.value[mode] ?: DefaultHidden[mode] ?: emptySet()

    // Off until shown with EDIT's "+", whatever was saved before they came (MEM, Paulo, Dec 8).
    /** Where the rows, columns and lists over the screen are (root pixels) while shown, for the EDIT card. */
    val occupied = androidx.compose.runtime.mutableStateMapOf<String, androidx.compose.ui.geometry.Rect>()

    private val OptIn = setOf("mem")
    private val shownState = mutableStateOf<Map<String, Set<String>>>(emptyMap())

    fun isHidden(mode: String, id: String): Boolean =
        if (id in OptIn) id !in (shownState.value[mode] ?: emptySet()) else id in hiddenIn(mode)

    fun toggleHidden(context: Context, mode: String, id: String) {
        if (id in OptIn) {
            val now = shownState.value[mode] ?: emptySet()
            val next = if (id in now) now - id else now + id
            shownState.value = shownState.value + (mode to next)
            prefs(context).edit().putStringSet("shown_$mode", next).apply()
            return
        }
        val now = hiddenIn(mode)
        val next = if (id in now) now - id else now + id
        hiddenState.value = hiddenState.value + (mode to next)
        prefs(context).edit().putStringSet("hidden_$mode", next).apply()
    }

    /** The row's items in the saved order; those never moved keep their place after the moved ones. */
    fun <T> ordered(mode: String, row: String, items: List<T>, id: (T) -> String): List<T> {
        val saved = orderState.value["$mode:$row"] ?: DefaultOrder["$mode:$row"] ?: return items
        return items.withIndex().sortedBy { (i, item) ->
            val at = saved.indexOf(id(item))
            if (at >= 0) at else saved.size + i
        }.map { it.value }
    }

    /** Rawr 17U fork: whether EDIT gave [id] a place of its own on this row. */
    fun isPlaced(mode: String, row: String, id: String): Boolean = orderState.value["$mode:$row"]?.contains(id) == true

    /** The row's keys in the order [ids] (dragged with EDIT, DockDrag.kt). */
    fun place(context: Context, mode: String, row: String, ids: List<String>) {
        orderState.value = orderState.value + ("$mode:$row" to ids)
        prefs(context).edit().putString("order_${mode}_$row", ids.joinToString(",")).apply()
    }

    /** An option key dragged from one of the two option rows to the other, each left in the order given. */
    fun moveToRow(context: Context, mode: String, id: String, from: String, fromIds: List<String>, to: String, toIds: List<String>) {
        place(context, mode, from, fromIds)
        place(context, mode, to, toIds)
        if (isPinned(mode == "video", id) != (to == "opt1")) togglePin(context, mode == "video", id)
    }

    /** RESET: the mode as it came - nothing hidden, the first order, the first options in the row above the picture. */
    fun reset(context: Context, mode: String, video: Boolean) {
        hiddenState.value = hiddenState.value - mode
        shownState.value = shownState.value - mode
        orderState.value = orderState.value.filterKeys { !it.startsWith("$mode:") }
        if (video) videoPins.value = videoDefault else photoPins.value = photoDefault
        prefs(context).edit().apply {
            remove("hidden_$mode")
            remove("shown_$mode")
            OrderRows.forEach { remove("order_${mode}_$it") }
            remove(if (video) "pins_video" else "pins_photo")
        }.apply()
    }

    private val OrderRows = listOf("opt1", "opt2", "val", "lens", "tune")

    // The first order where it differs from the code's (Paulo, Dec 7): in Video RES, CODEC, FPS, LOG, FORMAT, STAB.
    private val DefaultOrder = mapOf("video:opt1" to listOf("res", "codec", "fps", "log", "aspect", "stab"))
    private val Modes = listOf("photo", "video", "night")

    private fun prefs(context: Context) = context.applicationContext.getSharedPreferences(PREFS, Context.MODE_PRIVATE)

    /** A saved row with METER just before FILM, or after FLASH where FILM is not in it. */
    internal fun meterBeforeFilm(saved: List<String>): List<String> {
        val rest = saved - "meter"
        val at = if ("film" in rest) rest.indexOf("film") else rest.indexOf("flash") + 1
        return if (at == 0 && "film" !in rest) saved else rest.toMutableList().apply { add(at, "meter") }
    }

    private fun loadCustom(context: Context) {
        val p = prefs(context)
        hiddenState.value = buildMap {
            Modes.forEach { m -> p.getStringSet("hidden_$m", null)?.let { put(m, it.toSet()) } }
        }
        shownState.value = buildMap {
            Modes.forEach { m -> p.getStringSet("shown_$m", null)?.let { put(m, it.toSet()) } }
        }
        orderState.value = buildMap {
            Modes.forEach { m -> OrderRows.forEach { r ->
                p.getString("order_${m}_$r", null)?.takeIf { it.isNotBlank() }?.let { put("$m:$r", it.split(",")) }
            } }
        }
        // METER goes between FLASH and FILM (Paulo, Dec 25) in an order saved before it had that place: once.
        if (!p.getBoolean("meter_placed_once", false)) {
            val edit = p.edit().putBoolean("meter_placed_once", true)
            orderState.value["photo:opt1"]?.let { saved ->
                val placed = meterBeforeFilm(saved)
                orderState.value = orderState.value + ("photo:opt1" to placed)
                edit.putString("order_photo_opt1", placed.joinToString(","))
            }
            edit.apply()
        }
    }

    // The look of the dock's controls (mock-ups E1-E3, Dec 6). Relief: every option is a separate matte key, what is
    // set sinks and lights up, the lenses and the modes sit in a recessed track, Fn is a capsule. Flat: hairlines and
    // dots, as the dock first was. The tone colours only what is in use.
    private val reliefState = mutableStateOf(true)
    val relief: Boolean get() = state.value && reliefState.value
    val reliefChosen: Boolean get() = reliefState.value

    fun setRelief(context: Context, value: Boolean) {
        reliefState.value = value
        context.applicationContext.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().putBoolean("relief", value).apply()
    }

    // Rawr 17U fork (iG0Lka_ru on Telegram, Dec 10: the controls under the picture too dark over it): how dark the
    // backing behind the controls is where the picture runs under them (16:9 video, 3:2 and 16:9 photos), 0 to 1;
    // 0.55 as it was. Studio and Minimal (Classic has none there).
    const val BACKING_DEFAULT = .55f
    private val backingState = mutableStateOf(BACKING_DEFAULT)
    val backing: Float get() = backingState.value

    fun setBacking(context: Context, value: Float) {
        backingState.value = value.coerceIn(0f, 1f)
        context.applicationContext.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().putFloat("backing", backingState.value).apply()
    }

    /** A backing that was [base] at the default, scaled to the chosen darkness. */
    fun backingAlpha(base: Float): Float = (base * backing / BACKING_DEFAULT).coerceIn(0f, 1f)

    // Rawr 17U fork (asked for by iG0Lka, Dec 25): how solid the keys themselves are where the picture runs under them,
    // 0 (only their text) to 1 (as they were, the default). See KeysOverPicture.
    private val buttonsState = mutableStateOf(1f)
    val buttons: Float get() = buttonsState.value

    fun setButtons(context: Context, value: Float) {
        buttonsState.value = value.coerceIn(0f, 1f)
        context.applicationContext.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().putFloat("buttons", buttonsState.value).apply()
    }

    // Rawr 17U fork: the accent (marks, dots, the Fn disc, the text of what is in use) is the theme's, shared with
    // the previous layout (Settings > Layout > Colours); the tone of its own it had is gone.
    /** The tone: marks, dots, the Fn disc. */
    val Accent: Color get() = CapturePalette.color(ThemeColor.Accent)
    /** Text of what is in use. */
    val AccentText: Color get() = Accent
    val OnAccent: Color get() = if (Accent.luminance() > .45f) Color(0xFF111111) else Color.White

    val Hair = Color.White.copy(alpha = .10f)
    val Idle = Color(0xFFB9BCC2)
    val Label = Color(0xFF7D8087)
}

private val KeyTop = Color(0xFF28292D)
private val KeyBottom = Color(0xFF1A1A1D)

/** A raised matte key (or a sunk one) filling the box less the given inset. */
private fun DrawScope.dockKey(sunk: Boolean, insetX: Float, insetY: Float, radius: Float, alpha: Float = 1f) {
    val topLeft = Offset(insetX, insetY)
    val keySize = Size(size.width - 2 * insetX, size.height - 2 * insetY)
    val r = CornerRadius(radius, radius)
    if (!sunk) drawRoundRect(Color.Black.copy(alpha = .55f * alpha), topLeft + Offset(0f, 1.5.dp.toPx()), keySize, r)
    drawRoundRect(
        Brush.verticalGradient(
            if (sunk) listOf(Color(0xFF111113), Color(0xFF1B1B1E)) else listOf(KeyTop, KeyBottom),
            startY = insetY, endY = insetY + keySize.height
        ),
        topLeft, keySize, r, alpha = alpha
    )
    drawRoundRect(Color.White.copy(alpha = (if (sunk) .05f else .09f) * alpha), topLeft, keySize, r, style = Stroke(1.dp.toPx()))
}

/** The tone's short bar: what is set or in use. */
private fun DrawScope.dockMark(y: Float) {
    val w = 12.dp.toPx()
    drawRoundRect(DockLayout.Accent, Offset((size.width - w) / 2f, y), Size(w, 2.dp.toPx()), CornerRadius(1.dp.toPx(), 1.dp.toPx()))
}

/** A dock cell. Relief: a key, sunk with the tone's bar while selected. Flat: a hairline on its left, a dot at its foot. */
@Composable
internal fun Modifier.dockCell(selected: Boolean): Modifier = LocalKeysAlpha.current.let { keys -> drawBehind {
    if (DockLayout.relief) {
        dockKey(selected, 2.dp.toPx(), 2.5.dp.toPx(), 9.dp.toPx(), keys)
        if (selected) dockMark(3.5.dp.toPx())
    } else {
        drawLine(DockLayout.Hair, Offset(0f, 0f), Offset(0f, size.height), 1.dp.toPx())
        if (selected) drawCircle(DockLayout.Accent, 1.8.dp.toPx(), Offset(size.width / 2f, size.height - 3.dp.toPx()))
    }
} }

/** EDIT: the grey over a cell of [row], in the shape of its key (it was a square, out of the round corners: Paulo, Dec 28). */
@Composable
internal fun Modifier.dockEditShade(row: String): Modifier {
    val grey = Color.White.copy(alpha = .07f)
    if (row == "tune" && !DockLayout.relief) return background(grey, CapturePalette.shape())
    return drawBehind {
        if (!DockLayout.relief) { drawRect(grey); return@drawBehind }
        val (x, y, radius) = when (row) {  // as dockChip, dockThumb and dockCell draw them
            "tune" -> Triple(0.dp, 0.dp, 8.dp)
            "lens" -> Triple(2.dp, 3.dp, 10.dp)
            else -> Triple(2.dp, 2.5.dp, 9.dp)
        }
        val inset = Offset(x.toPx(), y.toPx())
        val r = radius.toPx()
        drawRoundRect(grey, inset, Size(size.width - 2 * inset.x, size.height - 2 * inset.y), CornerRadius(r, r))
    }
}

/** The dock's row: hairlines above and below it (flat only; the keys of the relief need none). */
internal fun Modifier.dockRow(): Modifier = drawBehind {
    if (DockLayout.relief) return@drawBehind
    drawLine(DockLayout.Hair, Offset(0f, 0f), Offset(size.width, 0f), 1.dp.toPx())
    drawLine(DockLayout.Hair, Offset(0f, size.height), Offset(size.width, size.height), 1.dp.toPx())
}

/** Relief: the recessed track the lenses and the modes sit in. */
@Composable
internal fun Modifier.dockTrack(): Modifier = LocalKeysAlpha.current.let { keys -> drawBehind {
    if (!DockLayout.relief) return@drawBehind
    val r = CornerRadius(13.dp.toPx(), 13.dp.toPx())
    drawRoundRect(Color(0xFF0C0C0E), Offset.Zero, size, r, alpha = keys)
    drawRoundRect(Color.White.copy(alpha = .06f * keys), Offset.Zero, size, r, style = Stroke(1.dp.toPx()))
} }

/** Relief: the raised key of the lens or mode in use, inside its track; a mode also gets the tone's dot on its left. */
@Composable
internal fun Modifier.dockThumb(selected: Boolean, dot: Boolean = false): Modifier = LocalKeysAlpha.current.let { keys -> drawBehind {
    if (!DockLayout.relief || !selected) return@drawBehind
    // Over the picture the one in use keeps a little of its key: its accent text was lost on a like colour (a red towel).
    dockKey(false, 2.dp.toPx(), 3.dp.toPx(), 10.dp.toPx(), keys.coerceAtLeast(.4f))
    if (dot) drawCircle(DockLayout.Accent, 2.dp.toPx(), Offset(9.dp.toPx(), size.height / 2f))
} }

/** Flat: a thin rule under the selected text of the lens line. */
internal fun Modifier.dockUnderline(selected: Boolean): Modifier = drawBehind {
    if (selected && !DockLayout.relief) drawLine(DockLayout.Accent, Offset(0f, size.height + 1.dp.toPx()), Offset(size.width, size.height + 1.dp.toPx()), 1.5.dp.toPx())
}

/** Flat: a dot at the foot of the box (the mode in use). */
internal fun Modifier.dockDotInside(on: Boolean): Modifier = drawBehind {
    if (on && !DockLayout.relief) drawCircle(DockLayout.Accent, 1.8.dp.toPx(), Offset(size.width / 2f, size.height - 2.5.dp.toPx()))
}

/** A dock option that is on: the tone's bar over it (relief) or a dot just under it (flat). */
internal fun Modifier.dockDot(on: Boolean): Modifier = drawBehind {
    if (!on) return@drawBehind
    if (DockLayout.relief) dockMark(-4.dp.toPx())
    else drawCircle(DockLayout.Accent, 1.8.dp.toPx(), Offset(size.width / 2f, size.height + 4.dp.toPx()))
}

/** Relief: a chip of a sheet as a key - raised, or sunk with the tone's bar while it is the one in use. */
@Composable
internal fun Modifier.dockChip(active: Boolean): Modifier = LocalKeysAlpha.current.let { keys -> drawBehind {
    dockKey(active, 0f, 0f, 8.dp.toPx(), keys)
    if (active) dockMark(2.dp.toPx())
} }

/** Relief: a dark frame around the gallery's picture. */
internal fun Modifier.dockFrame(radius: androidx.compose.ui.unit.Dp): Modifier = drawBehind {
    if (!DockLayout.relief) return@drawBehind
    val g = 3.dp.toPx()
    val r = CornerRadius(radius.toPx() + g, radius.toPx() + g)
    drawRoundRect(Color(0xFF1C1D20), Offset(-g, -g), Size(size.width + 2 * g, size.height + 2 * g), r)
    drawRoundRect(Color.White.copy(alpha = .10f), Offset(-g, -g), Size(size.width + 2 * g, size.height + 2 * g), r, style = Stroke(1.dp.toPx()))
}
