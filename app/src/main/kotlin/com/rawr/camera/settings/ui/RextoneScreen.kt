package com.rawr.camera.settings.ui

import android.graphics.Bitmap
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.gestures.detectVerticalDragGestures
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.zIndex
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.unit.dp
import com.rawr.camera.i18n.tr
import com.rawr.camera.model.TonemapCatalog
import com.rawr.camera.settings.architecture.*
import com.rawr.camera.settings.model.*
import android.app.Application
import android.widget.Toast
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.IntSize
import com.rawr.camera.renderer.RenderJob
import com.rawr.camera.renderer.RendererCanvas
import com.rawr.camera.renderer.RendererPreviewSession
import com.rawr.camera.renderer.RendererViewport
import com.rawr.camera.rextone.RextoneSession
import com.rawr.camera.storage.PickFiles
import com.rawr.camera.storage.launchPicker
import androidx.activity.compose.rememberLauncherForActivityResult
import kotlinx.coroutines.launch
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.lazy.grid.items
import com.rawr.camera.ui.icons.rounded.Movie
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.border
import androidx.compose.material.icons.automirrored.rounded.ArrowBack
import androidx.compose.material.icons.rounded.Add
import androidx.compose.material3.AlertDialog
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Info
import androidx.compose.material.icons.rounded.MoreVert
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import com.rawr.camera.ui.CaptureColors
import com.rawr.camera.ui.CaptureTheme
import com.rawr.camera.ui.CaptureText
import com.rawr.camera.ui.MutedLabelColor
import com.rawr.camera.ui.PanelColor
import com.rawr.camera.ui.TileColor
import com.rawr.camera.ui.icons.rounded.MonitorHeart

/** The look builder's tabs, in processing order. */
internal enum class RextoneTab(val label: String) {
    Spatial("Spatial"), Colour("Colour"), Curves("Curves"), Tonemap("Tonemap"), LookLut("Look LUT"), Film("Film")
}

private fun rextoneTag(slug: String) = SettingsTestTags.row("Rextone", slug)

/**
 * Rextone, the look builder: a slim header with the look in use, the reference picture, and a tab bar at the bottom.
 * Tapping a tab opens its controls above the bar; tapping it again, or swiping the panel down, hides them.
 * Styled like the capture screen.
 */
@Composable
internal fun RextoneSettings(state: SettingsUiState, dispatch: SettingsDispatch, onImportLut: (String?) -> Unit = {}) {
    val v = state.values
    var tab by rememberSaveable { mutableStateOf<RextoneTab?>(RextoneTab.Tonemap) }
    val stage = rememberRextoneStage(state, dispatch)
    var scopeMode by rememberSaveable { mutableIntStateOf(0) }
    var sheetOpen by rememberSaveable { mutableStateOf(false) }
    var waveMode by rememberSaveable { mutableStateOf(WaveMode.Luma) }
    var scopeBig by rememberSaveable { mutableStateOf(false) }
    val scopeUi = RextoneScopeUi(scopeMode, waveMode, scopeBig, { waveMode = WaveMode.entries[(waveMode.ordinal + 1) % WaveMode.entries.size] }, { scopeBig = !scopeBig })
    var curveOpen by rememberSaveable { mutableStateOf(false) }
    var curveChannel by rememberSaveable { mutableIntStateOf(0) }
    var curveBase by rememberSaveable { mutableStateOf(false) }
    var graphOpen by rememberSaveable { mutableStateOf(false) }
    val look = v.effectiveLook()
    val histogram by produceState<IntArray?>(null, stage.selectedId, stage.available) {
        value = stage.selectedId?.takeIf { it in stage.available }?.let { stage.session.sceneHistogram(it) }
    }
    val profileCurve by produceState<FloatArray?>(null, stage.selectedId, stage.available) {
        value = stage.selectedId?.takeIf { it in stage.available }?.let { stage.session.profileToneCurve(it) }
    }
    val setCurve = { points: List<CurvePoint> -> dispatch.invoke(SetLook(look.copy(curves = look.curves.with(curveChannel, points)))) }
    // Each editor gesture saves the curves first, so Undo steps back one gesture (or one Reset) at a time.
    val undo = remember { mutableStateListOf<Pair<GradingCurves, List<CurvePoint>>>() }
    val saveForUndo = { undo.add(look.curves to look.baseCurve); if (undo.size > 50) undo.removeAt(0); Unit }
    val setBase = { points: List<CurvePoint> -> dispatch.invoke(SetLook(look.withBaseCurve(points))) }
    CaptureTheme {
        CompositionLocalProvider(LocalCompactControls provides true) {
            BoxWithConstraints(Modifier.fillMaxSize().background(CaptureColors.Background).testTag(SettingsTestTags.sectionRoot("Rextone"))) {
                val width = maxWidth; val height = maxHeight
                val landscape = width > height
                val panel: @Composable (Modifier) -> Unit = { m ->
                    if (curveOpen) {
                        RextoneCurveBar(look.curves, curveChannel, { curveChannel = it },
                            { saveForUndo(); if (curveBase) setBase(emptyList()) else setCurve(GradingCurves.IDENTITY) }, { curveOpen = false }, m,
                            showChannels = !curveBase,
                            onStraight = if (curveBase) ({ saveForUndo(); setBase(listOf(CurvePoint(0f, 0f), CurvePoint(1f, 1f))) }) else null, canUndo = undo.isNotEmpty(),
                            onUndo = { undo.removeLastOrNull()?.let { (c, b) -> dispatch.invoke(SetLook(look.copy(curves = c, baseCurve = b))) } })
                    } else {
                        RextoneControls(state, dispatch, tab, { tab = null }, m, onImportLut, { undo.clear(); curveBase = true; curveOpen = true }) { undo.clear(); curveBase = false; curveOpen = true }
                    }
                }
                // Opening the film controls also turns film on; tapping again closes them (film stays as it is).
                val onFilm = {
                    curveOpen = false
                    if (tab == RextoneTab.Film) tab = null else {
                        tab = RextoneTab.Film
                        if (!v.filmOn()) dispatch.invoke(SetFilmSimEnabled(true))
                    }
                }
                val curveLayer: (@Composable BoxScope.() -> Unit)? = if (curveOpen) ({
                    if (curveBase) RextoneCurveEditor(GradingCurves(l = look.baseCurvePoints), 0, setBase, Modifier.fillMaxSize(),
                        null, CurveAxes.Linear, "Custom curve", onGestureStart = saveForUndo)
                    else RextoneCurveEditor(look.curves, curveChannel, setCurve, Modifier.fillMaxSize(), histogram, onGestureStart = saveForUndo)
                }) else null
                val activity = stage.preview?.state?.collectAsState()?.value?.activity.orEmpty()
                val graphLayer: (@Composable BoxScope.() -> Unit)? = ({
                    RextoneLookChip(v, dispatch, activity)
                    if (graphOpen && look.hasTonemapGraph()) RextoneGraphCard(look, histogram, v.activeProfileTone().renderExposure, profileCurve,
                        if (look.tonemap == LookTonemap.AgX) v.activeAgxValues().toNativeArray() else null)
                })
                Column(Modifier.fillMaxSize()) {
                    RextoneHeader(v, dispatch, scopeMode, { scopeMode = (scopeMode + 1) % 3 }, sheetOpen, look.hasTonemapGraph(), graphOpen, { graphOpen = !graphOpen }) { sheetOpen = !sheetOpen }
                    // Registered after the header's handler, so Back closes the curve editor before it leaves the screen.
                    BackHandler(enabled = curveOpen) { curveOpen = false }
                    if (landscape) {
                        Row(Modifier.weight(1f).fillMaxWidth()) {
                            RextoneStage(stage, scopeUi, state, dispatch, tab == RextoneTab.Film, onFilm, sheetOpen, { sheetOpen = false }, curveLayer, graphLayer, Modifier.weight(1f).fillMaxHeight())
                            if (tab != null || curveOpen) panel(Modifier.width(width * 0.38f).fillMaxHeight())
                        }
                    } else {
                        RextoneStage(stage, scopeUi, state, dispatch, tab == RextoneTab.Film, onFilm, sheetOpen, { sheetOpen = false }, curveLayer, graphLayer, Modifier.weight(1f).fillMaxWidth())
                        if (curveOpen) panel(Modifier.fillMaxWidth()) else if (tab != null) panel(Modifier.fillMaxWidth().height(if (tab == RextoneTab.Colour) minOf(height * 0.46f, 320.dp) else minOf(height * 0.34f, 210.dp)))
                    }
                    RextoneTabBar(tab, { rextoneTabChanged(state, it) }, { tab?.let { t -> rextoneResetTab(state, dispatch, t) } }) { curveOpen = false; tab = if (tab == it) null else it }
                }
            }
        }
    }
}

private val HEADER_HEIGHT = 44.dp

/** The tonemap graph over the bottom of the picture, above the reference strip. */
@Composable
private fun BoxScope.RextoneGraphCard(look: LookSettings, histogram: IntArray?, exposureEv: Float, profileCurve: FloatArray?,
                                      agxControls: FloatArray?) {
    Box(Modifier.align(Alignment.BottomCenter).fillMaxWidth().padding(start = 8.dp, end = 8.dp, bottom = THUMB + 20.dp)
        .background(Color.Black.copy(alpha = .74f), RoundedCornerShape(10.dp)).padding(10.dp)) {
        RextoneTonemapGraph(look, histogram, exposureEv, profileCurve, agxControls)
    }
}

/** The look being edited, small over the top left of the picture: its name, a dot while it has unsaved changes, and Save. */
@Composable
private fun BoxScope.RextoneLookChip(v: SettingsValues, dispatch: SettingsDispatch, activity: String) {
    val saved = v.activeSavedLook()
    val modified = v.isLookModified()
    val canSave = modified && saved?.builtIn == false
    Row(Modifier.align(Alignment.TopStart).padding(8.dp)
        .background(Color.Black.copy(alpha = .55f), RoundedCornerShape(8.dp)).padding(horizontal = 10.dp, vertical = 5.dp),
        verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        if (activity.isNotBlank()) {
            // The viewer's progress (demosaicing, applying look) takes the chip's place while it runs.
            CaptureText(activity, color = CaptureColors.AccentSoft, size = 11, modifier = Modifier.testTag(rextoneTag("activity")))
        } else {
            CaptureText(saved?.name ?: "Look", color = CaptureColors.Accent, size = 11, modifier = Modifier.testTag(rextoneTag("name")))
            if (modified) Box(Modifier.size(6.dp).background(CaptureColors.Accent, CircleShape).testTag(rextoneTag("dirty")))
            if (canSave) CaptureText("Save", color = Color.White, size = 11,
                modifier = Modifier.clickable { dispatch.invoke(SaveActiveLook) }.padding(start = 4.dp).testTag(rextoneTag("save")))
        }
    }
}

/** The look's name with the unsaved dot, and a menu with Revert / Save as new / Save (a built-in look cannot be saved over). */
@Composable
private fun RextoneHeader(v: SettingsValues, dispatch: SettingsDispatch, scopeMode: Int, onScope: () -> Unit, sheetOpen: Boolean,
                          graphAvailable: Boolean, graphOpen: Boolean, onGraph: () -> Unit, onSheet: () -> Unit) {
    val saved = v.activeSavedLook()
    val modified = v.isLookModified()
    var naming by remember { mutableStateOf(false) }
    var menu by remember { mutableStateOf(false) }
    val canSave = modified && saved?.builtIn == false
    var leaving by remember { mutableStateOf(false) }
    var info by remember { mutableStateOf(false) }
    val back = { if (modified) leaving = true else dispatch.invoke(NavigateBack) }
    BackHandler(onBack = back)
    Row(
        Modifier.fillMaxWidth().height(HEADER_HEIGHT).padding(start = 4.dp, end = 4.dp),
        verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)
    ) {
        IconButton(onClick = back, modifier = Modifier.testTag(SettingsTestTags.TOPBAR_BACK)) {
            Icon(Icons.AutoMirrored.Rounded.ArrowBack, contentDescription = "Back", tint = MaterialTheme.colorScheme.onSurface)
        }
        Spacer(Modifier.weight(1f))
        IconButton(onClick = onSheet, modifier = Modifier.testTag(rextoneTag("sheet"))) {
            val tint = if (sheetOpen) CaptureColors.Accent else MutedLabelColor
            Canvas(Modifier.size(20.dp)) {
                val g = 2.dp.toPx(); val c = (size.width - g) / 2
                for (i in 0..1) for (j in 0..1)
                    drawRoundRect(tint, Offset(i * (c + g), j * (c + g)), androidx.compose.ui.geometry.Size(c, c), androidx.compose.ui.geometry.CornerRadius(2.dp.toPx()))
            }
        }
        if (graphAvailable) IconButton(onClick = onGraph, modifier = Modifier.testTag(rextoneTag("graph"))) {
            val tint = if (graphOpen) CaptureColors.Accent else MutedLabelColor
            Canvas(Modifier.size(20.dp)) {
                val path = androidx.compose.ui.graphics.Path()
                path.moveTo(1.dp.toPx(), size.height - 2.dp.toPx())
                path.cubicTo(size.width * .45f, size.height - 2.dp.toPx(), size.width * .5f, 2.dp.toPx(), size.width - 1.dp.toPx(), 2.dp.toPx())
                drawPath(path, tint, style = androidx.compose.ui.graphics.drawscope.Stroke(width = 2.dp.toPx()))
            }
        }
        IconButton(onClick = onScope, modifier = Modifier.testTag(rextoneTag("scope"))) {
            Icon(com.rawr.camera.ui.icons.Icons.Rounded.MonitorHeart, contentDescription = "Scope: ${listOf("off", "waveform", "vectorscope")[scopeMode]}",
                tint = if (scopeMode == 0) MutedLabelColor else CaptureColors.Accent)
        }
        IconButton(onClick = { info = true }, modifier = Modifier.testTag(rextoneTag("info"))) {
            Icon(Icons.Rounded.Info, contentDescription = "About Rextone", tint = MutedLabelColor)
        }
        Box {
            IconButton(onClick = { menu = true }, modifier = Modifier.testTag(rextoneTag("menu"))) {
                Icon(Icons.Rounded.MoreVert, contentDescription = "Look menu", tint = MaterialTheme.colorScheme.onSurface)
            }
            DropdownMenu(expanded = menu, onDismissRequest = { menu = false }) {
                DropdownMenuItem(text = { Text(tr("Revert")) }, enabled = modified, modifier = Modifier.testTag(rextoneTag("revert")),
                    onClick = { menu = false; dispatch.invoke(RevertLook) })
                DropdownMenuItem(text = { Text(tr("Save as new")) }, modifier = Modifier.testTag(rextoneTag("save_as_new")),
                    onClick = { menu = false; naming = true })
                DropdownMenuItem(text = { Text(tr("Save")) }, enabled = canSave, modifier = Modifier.testTag(rextoneTag("save_menu")),
                    onClick = { menu = false; dispatch.invoke(SaveActiveLook) })
            }
        }
    }
    if (info) RextoneInfoDialog { info = false }
    if (naming) LookNameDialog("Save as new look", saved?.name.orEmpty(), "Save", { naming = false }) {
        dispatch.invoke(SaveLookAsNew(it))
        if (leaving) dispatch.invoke(NavigateBack)
    }
    if (leaving && !naming) {
        AlertDialog(
            onDismissRequest = { leaving = false },
            title = { Text(tr("Leave Rextone?")) },
            text = { Text(tr(if (canSave) "\"${saved?.name}\" has changes that are not saved." else "This look has changes that are not saved.")) },
            confirmButton = {
                Column(horizontalAlignment = Alignment.End) {
                    if (canSave) TextButton(onClick = { dispatch.invoke(SaveActiveLook); dispatch.invoke(NavigateBack) },
                        modifier = Modifier.testTag(rextoneTag("leave_save"))) { Text(tr("Save")) }
                    TextButton(onClick = { naming = true }, modifier = Modifier.testTag(rextoneTag("leave_save_new"))) { Text(tr("Save as new")) }
                    TextButton(onClick = { dispatch.invoke(RevertLook); dispatch.invoke(NavigateBack) },
                        modifier = Modifier.testTag(rextoneTag("leave_discard"))) { Text(tr("Discard changes")) }
                    TextButton(onClick = { leaving = false }, modifier = Modifier.testTag(rextoneTag("leave_stay"))) { Text(tr("Keep editing")) }
                }
            }
        )
    }
}

/** What the viewer and the reference strip need: the preview session, the references and the commands. */
internal class RextoneStageState(
    val session: RextoneSession, val references: List<LookReference>, val available: Set<String>,
    val selectedId: String?, val select: (String) -> Unit, val add: () -> Unit, val remove: (LookReference) -> Unit,
    val job: RenderJob?, val preview: RendererPreviewSession?
)

@Composable
private fun rememberRextoneStage(state: SettingsUiState, dispatch: SettingsDispatch): RextoneStageState {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    fun toast(text: String?) { if (!text.isNullOrBlank()) Toast.makeText(context, text, Toast.LENGTH_LONG).show() }
    val session = remember { RextoneSession(context.applicationContext as Application, ::toast) }
    DisposableEffect(session) { onDispose { session.close() } }
    val latest by rememberUpdatedState(state.values)
    val refs = state.values.rextoneReferences
    var selectedId by rememberSaveable { mutableStateOf<String?>(null) }
    val jobs by session.available.collectAsState()
    val job by session.job.collectAsState()
    val preview by session.preview.collectAsState()
    val have = remember(jobs) { jobs.filter { it.isReference }.map { it.id }.toSet() }
    LaunchedEffect(refs) { if (selectedId == null || refs.none { it.id == selectedId }) selectedId = refs.firstOrNull()?.id }
    LaunchedEffect(selectedId) { if (!session.select(selectedId)) toast("This picture is no longer on the phone. Remove it and pick it again.") }
    val look = state.values.effectiveLook()
    val v = state.values
    LaunchedEffect(look, v.rawrBaseTone, v.srgbTone, v.rec709Tone, v.agxTone, v.userLutProfiles, job?.id) { session.applyLook(latest) }
    val picker = rememberLauncherForActivityResult(PickFiles()) { uris ->
        if (uris.isNotEmpty()) scope.launch {
            var list = latest.rextoneReferences
            val room = (LookReference.MAX - list.size).coerceAtLeast(0)
            if (uris.size > room) toast("Only ${LookReference.MAX} pictures fit; the first $room were added")
            for (uri in uris.take(room)) {
                runCatching { session.add(uri, latest) }
                    .onSuccess { ref ->
                        list = list + ref
                        dispatch.invoke(SetRextoneReferences(list))
                        selectedId = ref.id
                    }
                    .onFailure { toast(it.message ?: "Could not use this file") }
            }
        }
    }
    return RextoneStageState(
        session, refs, have, selectedId, { selectedId = it },
        { if (refs.size >= LookReference.MAX) toast("Up to ${LookReference.MAX} pictures") else picker.launchPicker(context, DNG_MIME_TYPES) },
        { ref -> dispatch.invoke(SetRextoneReferences(latest.rextoneReferences - ref)); scope.launch { session.delete(ref.id) } },
        job, preview
    )
}

/** The viewer over the reference strip; the contact sheet or the curve editor can cover the picture. */
@Composable
private fun RextoneStage(
    stage: RextoneStageState, scope: RextoneScopeUi, state: SettingsUiState, dispatch: SettingsDispatch, filmOpen: Boolean, onFilm: () -> Unit,
    sheetOpen: Boolean, closeSheet: () -> Unit, curveLayer: (@Composable BoxScope.() -> Unit)?, graphLayer: (@Composable BoxScope.() -> Unit)?, modifier: Modifier
) {
    val v = state.values
    Box(modifier) {
        RextoneViewer(stage, scope, Modifier.fillMaxSize())
        if (sheetOpen) {
            RextoneSheet(stage, v, { stage.select(it); closeSheet() }, Modifier.fillMaxSize())
        } else if (curveLayer == null) {
            Row(Modifier.align(Alignment.BottomCenter).fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                Box(Modifier.weight(1f)) { RextoneStrip(stage) }
                val film = v.filmOn()
                Box(
                    Modifier.padding(end = 12.dp).size(THUMB).clip(RoundedCornerShape(10.dp))
                        .background(if (filmOpen) CaptureColors.Accent.copy(alpha = .28f) else TileColor)
                        .border(if (film || filmOpen) 2.dp else 1.dp, if (film || filmOpen) CaptureColors.Accent else Color(0xFF35383C), RoundedCornerShape(10.dp))
                        .clickable(onClick = onFilm).testTag(rextoneTag("film_button")),
                    contentAlignment = Alignment.Center
                ) {
                    Icon(com.rawr.camera.ui.icons.Icons.Rounded.Movie, contentDescription = "Film simulation",
                        tint = if (film) CaptureColors.Accent else Color.White, modifier = Modifier.size(22.dp))
                }
            }
        }
        if (!sheetOpen) graphLayer?.invoke(this)
        curveLayer?.invoke(this)
    }
}

/**
 * Every reference at once with the look on it. The pictures are rendered one after the other a moment after the look
 * stops changing, so the sheet follows the controls; tap one to open it in the viewer.
 */
@Composable
private fun RextoneSheet(stage: RextoneStageState, values: SettingsValues, onPick: (String) -> Unit, modifier: Modifier) {
    val tiles = remember { mutableStateMapOf<String, Bitmap>() }
    val latest by rememberUpdatedState(values)
    val look = values.effectiveLook()
    LaunchedEffect(look, values.rawrBaseTone, values.srgbTone, values.rec709Tone, values.agxTone, stage.references, stage.available) {
        // Wait for the sliders to settle.
        if (tiles.isNotEmpty()) kotlinx.coroutines.delay(600)
        // The picture in the viewer is already rendered with this look: shrink that frame instead of rendering it again
        // (which would also make the renderer leave the viewer's picture and come back to it).
        val shown = stage.selectedId?.let { id ->
            stage.preview?.state?.value?.takeIf { it.activity.isEmpty() && !it.failed }?.frame?.bitmap?.let { id to it }
        }
        if (shown != null) {
            val (id, frame) = shown
            val tile = kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.Default) {
                val scale = 480f / maxOf(frame.width, frame.height)
                if (scale >= 1f) frame else Bitmap.createScaledBitmap(frame, (frame.width * scale).toInt().coerceAtLeast(1), (frame.height * scale).toInt().coerceAtLeast(1), true)
            }
            tiles[id] = tile
        }
        for (ref in stage.references) {
            if (ref.id !in stage.available || (shown != null && ref.id == shown.first)) continue
            val tile = runCatching { stage.session.sheetTile(ref.id, latest) }.getOrNull()
            if (tile != null) tiles[ref.id] = tile
        }
    }
    androidx.compose.foundation.lazy.grid.LazyVerticalGrid(
        androidx.compose.foundation.lazy.grid.GridCells.Adaptive(150.dp),
        modifier.background(CaptureColors.Background).testTag(rextoneTag("sheet_grid")),
        contentPadding = PaddingValues(0.dp), horizontalArrangement = Arrangement.spacedBy(0.dp), verticalArrangement = Arrangement.spacedBy(0.dp)
    ) {
        items(stage.references.size) { i ->
            val ref = stage.references[i]
            val selected = ref.id == stage.selectedId
            Box(
                // Tiles touch; a hairline separates them and the picked one is outlined in the accent colour on top.
                Modifier.fillMaxWidth().aspectRatio(1.4f).background(TileColor)
                    .border(.5.dp, Color(0xFF35383C))
                    .then(if (selected) Modifier.zIndex(1f).border(2.dp, CaptureColors.Accent) else Modifier)
                    .clickable { onPick(ref.id) }.testTag(rextoneTag("sheet_${ref.id}")),
                contentAlignment = Alignment.Center
            ) {
                // Until its tile is rendered, the picture's own thumbnail (made once, kept with the copy) fills the cell.
                val thumbnail by produceState<Bitmap?>(null, ref.id) { value = stage.session.thumbnail(ref.id) }
                val tile = tiles[ref.id]
                (tile ?: thumbnail)?.let {
                    Image(it.asImageBitmap(), ref.name, contentScale = ContentScale.Fit, modifier = Modifier.fillMaxSize(),
                        alpha = if (tile != null) 1f else .5f)
                } ?: CaptureText("…", color = MutedLabelColor)
            }
        }
    }
}

/** The reference picture with the look applied. With no reference picked it shows the built-in chart as it is. */
@Composable
private fun RextoneViewer(stage: RextoneStageState, scope: RextoneScopeUi, modifier: Modifier) {
    val job = stage.job; val preview = stage.preview
    Box(modifier.background(MaterialTheme.colorScheme.background).testTag(rextoneTag("viewer")), contentAlignment = Alignment.Center) {
        if (job != null && preview != null) {
            val shown by preview.state.collectAsState()
            var zoom by remember(job.id) { mutableFloatStateOf(1f) }
            var offset by remember(job.id) { mutableStateOf(Offset.Zero) }
            var canvas by remember(job.id) { mutableStateOf(IntSize(1, 1)) }
            var viewport by remember(job.id) { mutableStateOf(IntSize(1, 1)) }
            LaunchedEffect(preview, zoom, offset, viewport, canvas) {
                preview.updateViewport(RendererViewport(zoom, offset.x, offset.y, viewport.width, viewport.height, canvas.width, canvas.height))
            }
            RendererCanvas(
                Modifier.fillMaxSize(), job, shown, RendererViewport(zoom, offset.x, offset.y, viewport.width, viewport.height, canvas.width, canvas.height),
                null, false, { z, o -> zoom = z; offset = o }, { viewport = it }, { canvas = it }, showActivity = false
            )
            LaunchedEffect(preview, scope.renderer) { preview.setScope(scope.renderer) }
            if (scope.kind != 0) RextoneScopeCard(scope, shown.frame?.waveform, Modifier.align(if (scope.expanded) Alignment.Center else Alignment.TopEnd).padding(10.dp))
        } else {
            if (stage.references.isEmpty()) {
                Column(horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.spacedBy(10.dp)) {
                    RextoneImportButton("Add a DNG", rextoneTag("add_reference_big"), stage.add, Modifier.width(200.dp))
                    CaptureText("Up to 12.5 MP", color = MutedLabelColor, size = 10)
                }
            } else {
                CaptureText("Opening the picture…", color = MutedLabelColor)
            }
        }
    }
}

/** The reference pictures as thumbnails: tap to show one, press and hold to remove it, the last tile adds a DNG (up to 12.5 MP). */
@Composable
private fun RextoneStrip(stage: RextoneStageState) {
    var removing by remember { mutableStateOf<LookReference?>(null) }
    removing?.let { ref ->
        AlertDialog(
            onDismissRequest = { removing = null },
            title = { Text(tr("Remove this picture?")) },
            text = { Text(ref.name) },
            confirmButton = { TextButton(onClick = { stage.remove(ref); removing = null }, modifier = Modifier.testTag(rextoneTag("remove_confirm"))) { Text(tr("Remove")) } },
            dismissButton = { TextButton(onClick = { removing = null }) { Text(tr("Keep")) } }
        )
    }
    Row(Modifier.fillMaxWidth().horizontalScroll(rememberScrollState())
        .padding(horizontal = 12.dp, vertical = 8.dp).testTag(rextoneTag("strip")),
        horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = Alignment.CenterVertically) {
        stage.references.forEach { ref ->
            val selected = ref.id == stage.selectedId
            val present = ref.id in stage.available
            val picture by produceState<Bitmap?>(null, ref.id, present) { value = if (present) stage.session.thumbnail(ref.id) else null }
            Box(
                Modifier.size(THUMB).clip(RoundedCornerShape(10.dp)).background(TileColor)
                    .border(if (selected) 2.dp else 1.dp, if (selected) CaptureColors.Accent else Color(0xFF35383C), RoundedCornerShape(10.dp))
                    .combinedClickable(onClick = { stage.select(ref.id) }, onLongClick = { removing = ref }).testTag(rextoneTag("reference_${ref.id}"))
            ) {
                picture?.let {
                    Image(it.asImageBitmap(), ref.name, contentScale = ContentScale.Crop, modifier = Modifier.fillMaxSize(),
                        alpha = if (selected) 1f else .72f)
                }
            }
        }
        Box(
            Modifier.size(THUMB).clip(RoundedCornerShape(10.dp)).background(TileColor).clickable(onClick = stage.add)
                .testTag(rextoneTag("add_reference")),
            contentAlignment = Alignment.Center
        ) { Icon(Icons.Rounded.Add, contentDescription = "Add a DNG", tint = MutedLabelColor) }
    }
}

private val THUMB = 44.dp

/** A camera or working colour space a LUT can expect or produce: its gamut and its transfer function. */
private data class LutSpace(val label: String, val gamut: LutGamut, val transfer: LutTransfer)

private val LUT_SPACES = listOf(
    LutSpace("DaVinci Wide Gamut / Intermediate", LutGamut.DaVinciWideGamut, LutTransfer.DaVinciIntermediate),
    LutSpace("ARRI LogC3 / Wide Gamut 3", LutGamut.ArriWideGamut3, LutTransfer.LogC3),
    LutSpace("Sony S-Log3 / S-Gamut3.Cine", LutGamut.SonySGamut3Cine, LutTransfer.SLog3),
    LutSpace("Panasonic V-Log / V-Gamut", LutGamut.PanasonicVGamut, LutTransfer.VLog),
    LutSpace("FUJIFILM F-Log2 C / F-Gamut C", LutGamut.FujifilmFGamutC, LutTransfer.FLog2C),
    LutSpace("ACEScg (linear)", LutGamut.AcesCgAp1, LutTransfer.Linear),
    LutSpace("Rec.2020 (linear)", LutGamut.Rec2020, LutTransfer.Linear)
)

/**
 * What a technical LUT expects and gives back. The picture is converted into the LUT's input space before it and, when
 * the LUT does not output a finished picture, out of its output space after it, so only the LUT's own spaces are named.
 * "Custom" opens the gamut and transfer rows for a combination that is not listed.
 */
@Composable
private fun TechnicalLutSpaces(lut: ImportedLutProfile, dispatch: SettingsDispatch, tag: (String) -> String) {
    var custom by remember(lut.id) { mutableStateOf(false) }
    val input = LUT_SPACES.firstOrNull { it.gamut == lut.inputGamut && it.transfer == lut.inputTransfer }
    val customLabel = "Custom"
    val inputChoices = LUT_SPACES.map { it.label } + customLabel
    DropdownChoiceRow("LUT input", if (custom || input == null) customLabel else input.label, inputChoices, { it },
        testTag = tag("technical_lut_input")) { choice ->
        val space = LUT_SPACES.firstOrNull { it.label == choice }
        custom = space == null
        if (space != null) {
            dispatch.invoke(SetUserLutInputGamut(lut.id, space.gamut)); dispatch.invoke(SetUserLutInputTransfer(lut.id, space.transfer))
        }
    }
    if (custom || input == null) {
        // Display-encoded transfers are left out: such a LUT would count as a Look LUT.
        DropdownChoiceRow("Input gamut", lut.inputGamut, LutGamut.entries, { it.label },
            testTag = tag("technical_lut_gamut")) { dispatch.invoke(SetUserLutInputGamut(lut.id, it)) }
        DropdownChoiceRow("Input transfer", lut.inputTransfer, LutTransfer.entries.filter { it !in DISPLAY_TRANSFERS }, { it.label },
            testTag = tag("technical_lut_transfer")) { dispatch.invoke(SetUserLutInputTransfer(lut.id, it)) }
    }
    val converts = lut.afterLut == AfterLutAction.ConvertToJpegSrgb
    val output = LUT_SPACES.firstOrNull { it.gamut == lut.outputGamut && it.transfer == lut.outputTransfer }
    val ready = "Display-ready"
    val outputChoices = listOf(ready) + LUT_SPACES.map { it.label }
    DropdownChoiceRow("LUT output", if (!converts) ready else output?.label ?: ready, outputChoices, { it },
        testTag = tag("technical_lut_output")) { choice ->
        val space = LUT_SPACES.firstOrNull { it.label == choice }
        if (space == null) dispatch.invoke(SetUserLutAfterAction(lut.id, AfterLutAction.UseDirectly))
        else {
            dispatch.invoke(SetUserLutOutputGamut(lut.id, space.gamut)); dispatch.invoke(SetUserLutOutputTransfer(lut.id, space.transfer))
            dispatch.invoke(SetUserLutAfterAction(lut.id, AfterLutAction.ConvertToJpegSrgb))
        }
    }
}

private val DISPLAY_TRANSFERS = setOf(LutTransfer.SRgb, LutTransfer.Gamma22, LutTransfer.Gamma24, LutTransfer.Rec709)

/** The types a DNG is served as. Octet-stream is left out on purpose: it would make the picker list every file. */
private val DNG_MIME_TYPES = arrayOf("image/x-adobe-dng", "image/dng", "image/x-dng")

/** The controls of the open tab, in a dark panel above the tab bar; swipe down to hide it. */
@Composable
private fun RextoneControls(state: SettingsUiState, dispatch: SettingsDispatch, tab: RextoneTab?, hide: () -> Unit, modifier: Modifier, onImportLut: (String?) -> Unit, onEditBase: () -> Unit, onEditCurves: () -> Unit) {
    if (tab == null) return
    var drag by remember { mutableFloatStateOf(0f) }
    var part by rememberSaveable { mutableStateOf(SpatialPart.LocalTone) }
    var colourPart by rememberSaveable { mutableStateOf(ColourPart.Balance) }
    var colourSub by rememberSaveable { mutableIntStateOf(0) }
    var filmPart by rememberSaveable { mutableStateOf(FilmSimSection.Presets) }
    var filmDetail by rememberSaveable { mutableStateOf<FilmSimDetail?>(null) }
    val look = state.values.effectiveLook()
    val luts = state.values.userLutProfiles
    val technicalLuts = luts.filterNot { it.isScreenLut() }.map { it.id }
    Column(
        modifier.background(PanelColor).testTag(rextoneTag("tray"))
            .pointerInput(Unit) {
                detectVerticalDragGestures(onDragEnd = { if (drag > 60f) hide(); drag = 0f }) { _, dy -> drag += dy }
            }
    ) {
        Box(Modifier.weight(1f).fillMaxWidth()) {
            Column(Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(horizontal = 16.dp, vertical = 4.dp)) {
                RextoneTabContent(tab, state, dispatch, onImportLut, part, colourPart, onEditCurves, filmPart, filmDetail, { filmPart = it }, { filmDetail = it }, onEditBase, colourSub, { colourSub = it })
            }
        }
        when (tab) {
            RextoneTab.Tonemap -> {
                val tonemaps = LookTonemap.entries
                RextoneChoices(tonemaps.map { it.label }, tonemaps.indexOf(look.tonemap), { lookEditorTag("tonemap_${tonemaps[it].name.lowercase()}") }) { i ->
                    val t = tonemaps[i]
                    val technical = look.technicalLutId?.takeIf { it in technicalLuts } ?: technicalLuts.firstOrNull()
                    dispatch.invoke(SetLook(look.copy(tonemap = t, technicalLutId = if (t == LookTonemap.TechnicalLut) technical else look.technicalLutId)))
                }
            }
            RextoneTab.Spatial -> RextoneChoices(SpatialPart.entries.map { it.label }, part.ordinal,
                { lookEditorTag("spatial_${SpatialPart.entries[it].name.lowercase()}") }) { part = SpatialPart.entries[it] }
            RextoneTab.Colour -> RextoneChoices(ColourPart.entries.map { it.label }, colourPart.ordinal,
                { lookEditorTag("colour_${ColourPart.entries[it].name.lowercase()}") },
                { RextoneColourParts.changed(look, ColourPart.entries[it]) }) { colourPart = ColourPart.entries[it]; colourSub = 0 }
            RextoneTab.Film -> RextoneChoices(RextoneFilmParts.map { it.title }, RextoneFilmParts.indexOf(filmPart),
                { lookEditorTag("film_part_${RextoneFilmParts[it].name.lowercase()}") }) { filmPart = RextoneFilmParts[it]; filmDetail = null }
            else -> Unit
        }
    }
}

/** The look tab a Rextone tab edits; the film controls belong to no tab. */
private fun RextoneTab.lookTab(): LookTab? = when (this) {
    RextoneTab.Spatial -> LookTab.Spatial; RextoneTab.Colour -> LookTab.Colour; RextoneTab.Curves -> LookTab.Curves
    RextoneTab.Tonemap -> LookTab.Tonemap; RextoneTab.LookLut -> LookTab.LookLut; RextoneTab.Film -> null
}

/** Whether a tab holds edits; the Tonemap tab also counts the render exposure, which lives outside the look. */
private fun rextoneTabChanged(state: SettingsUiState, tab: RextoneTab): Boolean {
    val lookTab = tab.lookTab() ?: return false
    val exposure = tab == RextoneTab.Tonemap && state.values.activeProfileTone().renderExposure != TonemapCatalog.renderExposure.defaultValue
    return state.values.effectiveLook().isTabChanged(lookTab) || exposure
}

private fun rextoneResetTab(state: SettingsUiState, dispatch: SettingsDispatch, tab: RextoneTab) {
    val lookTab = tab.lookTab() ?: return
    dispatch.invoke(SetLook(state.values.effectiveLook().resetTab(lookTab)))
    if (tab == RextoneTab.Tonemap) dispatch.invoke(SetNumericValue(ImageToneNumericParameter.RenderExposure, TonemapCatalog.renderExposure.defaultValue))
}

/** The parts of the Colour tab; one is shown at a time. */
internal enum class ColourPart(val label: String, val subs: List<String> = emptyList()) {
    Balance("Balance"),
    Ranges("Ranges", listOf("Chroma", "Saturation", "Brilliance", "Masks")),
    Ways("4 ways", listOf("Shadows", "Mid-tones", "Highlights", "Global")),
    Equalizer("Equalizer", listOf("Hue", "Saturation", "Brightness", "Options")),
    Limit("Scene limit")
}

/** A second, smaller row of choices at the top of a panel's controls, for the sections inside one part. */
@Composable
private fun RextoneSubChoices(labels: List<String>, selected: Int, tagFor: (Int) -> String, marked: (Int) -> Boolean,
                              onSelect: (Int) -> Unit) {
    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
        Row(Modifier.weight(1f).horizontalScroll(rememberScrollState()), verticalAlignment = Alignment.CenterVertically) {
            labels.forEachIndexed { i, label ->
                Row(Modifier.height(36.dp).clickable { onSelect(i) }.padding(end = 16.dp).testTag(tagFor(i)), verticalAlignment = Alignment.CenterVertically) {
                    CaptureText(label, color = if (i == selected) CaptureColors.Accent else com.rawr.camera.ui.LabelColor, size = 10, maxLines = 1)
                    if (marked(i)) ChangedDot()
                }
            }
        }
    }
}

/** A small accent dot after a choice: something inside it is not at its default. */
@Composable
private fun ChangedDot() {
    Box(Modifier.padding(start = 4.dp).size(5.dp).background(CaptureColors.Accent, CircleShape))
}

/** A full-width outlined button with a plus, for adding a file. */
@Composable
private fun RextoneImportButton(label: String, testTag: String, onClick: () -> Unit, modifier: Modifier = Modifier.fillMaxWidth().padding(vertical = 8.dp), showPlus: Boolean = true) {
    Row(
        modifier.height(40.dp).clip(RoundedCornerShape(9.dp))
            .border(1.dp, CaptureColors.Accent.copy(alpha = .6f), RoundedCornerShape(9.dp))
            .clickable(onClick = onClick).testTag(testTag),
        horizontalArrangement = Arrangement.Center, verticalAlignment = Alignment.CenterVertically
    ) {
        if (showPlus) {
            Icon(Icons.Rounded.Add, contentDescription = null, tint = CaptureColors.Accent, modifier = Modifier.size(18.dp))
            Spacer(Modifier.width(8.dp))
        }
        CaptureText(label, color = CaptureColors.Accent)
    }
}

/** The parts of the Spatial tab; one is shown at a time. */
internal enum class SpatialPart(val label: String) { LocalTone("Local tone"), Dehaze("Dehaze") }

/**
 * A strip of choices pinned to the bottom of the panel, just above the tabs, drawn like the capture screen's look strip:
 * plain labels, the picked one in the accent colour. Scrolls sideways when there are many.
 */
@Composable
private fun RextoneChoices(labels: List<String>, selected: Int, tagFor: (Int) -> String, marked: (Int) -> Boolean = { false }, onSelect: (Int) -> Unit) {
    Row(Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()).padding(horizontal = 4.dp),
        horizontalArrangement = Arrangement.spacedBy(0.dp), verticalAlignment = Alignment.CenterVertically) {
        labels.forEachIndexed { i, label ->
            val on = i == selected
            Row(
                Modifier.height(44.dp).clickable { onSelect(i) }.padding(horizontal = 14.dp).testTag(tagFor(i)),
                verticalAlignment = Alignment.CenterVertically
            ) {
                CaptureText(label, color = if (on) CaptureColors.Accent else com.rawr.camera.ui.LabelColor, maxLines = 1)
                if (marked(i)) ChangedDot()
            }
        }
    }
}

/** Tabs along the bottom; the open one is in the accent colour, a dot marks tabs with edits, and Reset (right end) clears the open tab. */
@Composable
private fun RextoneTabBar(open: RextoneTab?, changed: (RextoneTab) -> Boolean, onReset: () -> Unit, onTab: (RextoneTab) -> Unit) {
    Row(Modifier.fillMaxWidth().background(CaptureColors.Surface).navigationBarsPadding().height(44.dp), verticalAlignment = Alignment.CenterVertically) {
        Row(Modifier.weight(1f).fillMaxHeight().horizontalScroll(rememberScrollState())) {
            RextoneTab.entries.filter { it != RextoneTab.Film }.forEach { t ->
                val selected = t == open
                Box(
                    Modifier.widthIn(min = 56.dp).padding(horizontal = 9.dp).fillMaxHeight().clickable { onTab(t) }.testTag(rextoneTag("tab_${t.name.lowercase()}")),
                    contentAlignment = Alignment.Center
                ) {
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        CaptureText(t.label, color = if (selected) CaptureColors.Accent else MutedLabelColor, maxLines = 1)
                        if (changed(t)) ChangedDot()
                    }
                    if (selected) Box(Modifier.align(Alignment.TopCenter).width(24.dp).height(2.dp).background(CaptureColors.Accent))
                }
            }
        }
        if (open != null && changed(open)) {
            Box(Modifier.fillMaxHeight().clickable(onClickLabel = "Reset ${open.label}", onClick = onReset).padding(horizontal = 16.dp).testTag(rextoneTag("reset_${open.name.lowercase()}")), contentAlignment = Alignment.Center) {
                CaptureText("Reset", color = CaptureColors.Accent, size = 11, maxLines = 1)
            }
        }
    }
}

@Composable
internal fun RextoneTabContent(tab: RextoneTab, state: SettingsUiState, dispatch: SettingsDispatch, onImportLut: (String?) -> Unit = {}, part: SpatialPart = SpatialPart.LocalTone,
    colourPart: ColourPart = ColourPart.Balance, onEditCurves: () -> Unit = {},
    filmPart: FilmSimSection = FilmSimSection.Presets, filmDetail: FilmSimDetail? = null,
    onFilmPart: (FilmSimSection) -> Unit = {}, onFilmDetail: (FilmSimDetail?) -> Unit = {}, onEditBase: () -> Unit = {},
    colourSub: Int = 0, onColourSub: (Int) -> Unit = {}) {
    val v = state.values
    val look = v.effectiveLook()
    fun set(next: LookSettings) = dispatch.invoke(SetLook(next))
    val luts = v.userLutProfiles
    val technicalLuts = luts.filterNot { it.isScreenLut() }.map { it.id }
    val screenLuts = luts.filter { it.isScreenLut() }.map { it.id }
    fun lutName(id: String?) = luts.firstOrNull { it.id == id }?.name?.takeIf { it.isNotBlank() } ?: "None"
    fun tag(slug: String) = lookEditorTag(slug)
    @Composable
    fun slider(label: String, value: Float, min: Float, max: Float, step: Float, decimals: Int, default: Float,
               unit: String = "", testTag: String? = null, enabled: Boolean = true, trackColors: List<Color>? = null, onChange: (Float) -> Unit) =
        StandaloneNumericSliderRow(identity = "look_${testTag ?: label}", label = label, minimum = min, maximum = max,
            step = step, decimals = decimals, value = value, defaultValue = default, unit = unit, testTag = testTag,
            enabled = enabled, trackColors = trackColors, onValueChange = onChange)
    val d = LookSettings()
    val hueWheel = remember { RextoneColourScale.hueRamp(-180.0, 180.0) }
    // A LUT just imported is put to use: a screen LUT as the look LUT, a technical one as the tonemap.
    var knownLuts by remember { mutableStateOf<Set<String>?>(null) }
    var importAsTechnical by remember { mutableStateOf(false) }
    val importLut = { technical: Boolean -> importAsTechnical = technical; knownLuts = luts.map { it.id }.toSet(); onImportLut(null) }
    LaunchedEffect(luts) {
        val before = knownLuts ?: return@LaunchedEffect
        luts.firstOrNull { it.id !in before }?.let { added ->
            knownLuts = null
            // Imported from the Technical LUT panel: it is a technical LUT whatever it says about its input, so a
            // display-encoded one is given the DaVinci input (change it on the rows under the picker).
            if (importAsTechnical && added.isScreenLut()) {
                dispatch.invoke(SetUserLutInputGamut(added.id, LutGamut.DaVinciWideGamut))
                dispatch.invoke(SetUserLutInputTransfer(added.id, LutTransfer.DaVinciIntermediate))
            }
            set(if (added.isScreenLut() && !importAsTechnical) look.copy(lookLutId = added.id)
                else look.copy(tonemap = LookTonemap.TechnicalLut, technicalLutId = added.id))
        }
    }
    CompositionLocalProvider(LocalOpenHint provides remember { mutableStateOf<String?>(null) }) {
    Column(Modifier.fillMaxWidth()) {
        when (tab) {
            RextoneTab.Tonemap -> {
                SettingsGroup(
                    title = "Tonemap",
                    description = "The tonemap and its main controls."
                ) {
                    StandaloneNumericSliderRow(
                        identity = "look_exposure",
                        label = TonemapCatalog.renderExposure.longLabel,
                        minimum = TonemapCatalog.renderExposure.minimum,
                        maximum = TonemapCatalog.renderExposure.maximum,
                        step = TonemapCatalog.renderExposure.step,
                        decimals = TonemapCatalog.renderExposure.decimals,
                        value = v.activeProfileTone().renderExposure,
                        defaultValue = TonemapCatalog.renderExposure.defaultValue,
                        unit = " EV",
                        testTag = tag("exposure"),
                        onValueChange = { dispatch.invoke(SetNumericValue(ImageToneNumericParameter.RenderExposure, it)) }
                    )
                    when (look.tonemap) {
                        LookTonemap.TechnicalLut -> {
                            SettingDivider()
                            if (technicalLuts.isEmpty()) {
                                SettingsRow("Technical LUT", "None yet, rendering as RAWR NTRL", testTag = tag("technical_lut_none"))
                            } else DropdownChoiceRow("Technical LUT", look.technicalLutId ?: "", technicalLuts, { lutName(it) },
                                testTag = tag("technical_lut")) { set(look.copy(technicalLutId = it)) }
                            luts.firstOrNull { it.id == look.technicalLutId && it.id in technicalLuts }?.let { lut -> TechnicalLutSpaces(lut, dispatch, ::tag) }
                            RextoneImportButton("Import .cube LUT", tag("technical_lut_import"), { importLut(true) })
                        }
                        LookTonemap.AgX -> {
                            DropdownChoiceRow("Variation", v.regularAgxPreset(), AgxPreset.entries, { it.lookLabel },
                                testTag = tag("agx_variation")) { dispatch.invoke(SetAgxPreset(it)) }
                        }
                        LookTonemap.Sigmoid -> {
                            Hinted("sigmoid_contrast", "Steepness of the middle of the curve. Higher is punchier, with darker shadows and brighter highlights.") {
                                slider("Contrast", look.sigmoidContrast, 0.1f, 10f, 0.01f, 2, d.sigmoidContrast,
                                    testTag = tag("sigmoid_contrast")) { set(look.copy(sigmoidContrast = it)) }
                            }
                            Hinted("sigmoid_skew", "Moves the pivot of the curve. Positive values give the highlights more room, negative values give the shadows more.") {
                                slider("Skew", look.sigmoidSkew, -1f, 1f, 0.01f, 2, d.sigmoidSkew, testTag = tag("sigmoid_skew")) {
                                    set(look.copy(sigmoidSkew = it))
                                }
                            }
                            SigmoidExtraRows(look, ::set)
                        }
                        LookTonemap.Filmic -> {
                            Hinted("filmic_white", "How many stops above middle grey the curve covers. A wider range keeps more highlight detail and flattens contrast.") {
                                slider("White relative exposure", look.filmicWhite, 0.1f, 16f, 0.01f, 2, d.filmicWhite, " EV",
                                    tag("filmic_white")) { set(look.copy(filmicWhite = it)) }
                            }
                            Hinted("filmic_black", "How many stops below middle grey the curve covers. A wider range keeps more shadow detail and flattens contrast.") {
                                slider("Black relative exposure", look.filmicBlack, -16f, -0.1f, 0.01f, 2, d.filmicBlack, " EV",
                                    tag("filmic_black")) { set(look.copy(filmicBlack = it)) }
                            }
                            Hinted("filmic_contrast", "Slope of the curve around middle grey.") {
                                slider("Contrast", look.filmicContrast, 0f, 5f, 0.01f, 2, d.filmicContrast,
                                    testTag = tag("filmic_contrast")) { set(look.copy(filmicContrast = it)) }
                            }
                            FilmicExtraRows(look, ::set)
                        }
                        LookTonemap.CustomCurve -> {
                            SettingDivider()
                            val preserve = listOf("None", "Luminance", "Max RGB", "Average RGB", "Sum RGB", "Norm RGB", "Basic power")
                            Hinted("curve_preserve", "How the curve is applied to colour.\n" +
                                "None: each channel separately; colours can shift and saturate in bright areas.\n" +
                                "Luminance: brightness only, colour ratios kept; true colour, may look slightly dull.\n" +
                                "Max RGB: the brightest channel is the reference; safe against clipping, gentle look.\n" +
                                "Average RGB: the mean of the three channels.\n" +
                                "Sum RGB: the total of the three channels.\n" +
                                "Norm RGB: the vector length of the colour.\n" +
                                "Basic power: a power norm, between Max and Norm.") {
                                DropdownChoiceRow("Preserve colors", look.curvePreserve, preserve.indices.toList(), { preserve[it] },
                                    testTag = tag("curve_preserve")) { set(look.copy(curvePreserve = it)) }
                            }
                            SettingDivider()
                            RextoneImportButton("Edit curve", tag("curve_edit"), onEditBase, showPlus = false)
                        }
                        LookTonemap.ProfileCurve -> ProfileCurveRows(look, ::set)
                        LookTonemap.Ntrl -> Unit
                    }
                }
                if (look.tonemap == LookTonemap.AgX && v.isAgxActive()) {
                    val agx = v.activeAgxValues()
                    val defaults = v.activeAgxDefaults()
                    @Composable
                    fun agxGroup(group: AgxGroup) = SettingsGroup(title = group.title) {
                        AgxCatalog.group(group).forEach { spec ->
                            Hinted("agx_${spec.parameter.name}", agxHint(spec.parameter)) {
                                StandaloneNumericSliderRow(
                                    identity = "agx_${spec.parameter.name}", label = spec.longLabel,
                                    minimum = spec.minimum, maximum = spec.maximum, step = spec.step, decimals = spec.valueDecimals,
                                    value = agx.valueOf(spec.parameter), defaultValue = defaults.valueOf(spec.parameter),
                                    valueFormatter = { spec.format(it) }, dimDisabledText = false,
                                    onValueChange = { dispatch.invoke(SetAgxValue(spec.parameter, it)) }
                                )
                            }
                        }
                    }
                    listOf(AgxGroup.Range, AgxGroup.Curve, AgxGroup.Look).forEach { agxGroup(it) }
                    CollapsibleSettingsCard("More", testTag = tag("agx_more")) {
                        listOf(AgxGroup.AdvancedCurve, AgxGroup.Before, AgxGroup.After).forEach { agxGroup(it) }
                    }
                }
            }
            RextoneTab.Spatial -> {
                if (part == SpatialPart.LocalTone) SettingsGroup(
                    title = "Local tone",
                    description = "Automatic compresses only scenes wider than Range, region by region, keeping local contrast. Shadows, Highlights and Local contrast act on top, with or without Automatic."
                ) {
                    SettingsSwitchRow("Local tone", look.localToneOn, testTag = tag("local_tone_on")) { set(look.copy(localToneOn = it)) }
                    SettingsSwitchRow("Use in video", look.localToneInVideo, enabled = look.localToneOn,
                        supportingText = "Local tone in video and its viewfinder. Photos always use the look's own settings.",
                        testTag = tag("local_tone_in_video")) { set(look.copy(localToneInVideo = it)) }
                    DropdownChoiceRow("Preset", look.localToneLevel.takeIf { it != LocalToneLevel.Off },
                        listOf<LocalToneLevel?>(null) + LocalToneLevel.entries.filter { it != LocalToneLevel.Off },
                        { it?.label ?: "Custom" }, enabled = look.localToneOn, testTag = tag("dynamic_range")) {
                        it?.let { level -> set(look.withLocalTone(level)) }
                    }
                    SettingsSwitchRow("Automatic", look.localToneAuto, enabled = look.localToneOn, testTag = tag("dynamic_range_auto")) {
                        set(look.copy(localToneAuto = it))
                    }
                    slider("Range", look.localToneTarget, LookSettings.DR_TARGET_MIN, LookSettings.DR_TARGET_MAX, 0.05f, 2,
                        d.localToneTarget, " stops", tag("dynamic_range_target"), enabled = look.localToneOn && look.localToneAuto) {
                        set(look.copy(localToneTarget = it))
                    }
                    slider("Shadows", look.localToneShadows, -100f, 100f, 0.5f, 1, 0f, testTag = tag("dynamic_range_shadows"),
                        enabled = look.localToneOn) { set(look.copy(localToneShadows = it)) }
                    slider("Highlights", look.localToneHighlights, -100f, 100f, 0.5f, 1, 0f,
                        testTag = tag("dynamic_range_highlights"), enabled = look.localToneOn) { set(look.copy(localToneHighlights = it)) }
                    slider("Local contrast", look.localToneDetail, -100f, 100f, 0.5f, 1, 0f, testTag = tag("dynamic_range_detail"),
                        enabled = look.localToneOn) { set(look.copy(localToneDetail = it)) }
                }
                if (part == SpatialPart.Dehaze) SettingsGroup(
                    title = "Dehaze",
                    description = "Removes the veil of scattered light. Strength is how much of it goes; Distance limits how far into the haze the correction reaches."
                ) {
                    SettingsSwitchRow("Dehaze", look.dehazeOn, testTag = tag("dehaze_on")) { set(look.copy(dehazeOn = it)) }
                    SettingsSwitchRow("Use in video", look.dehazeInVideo, enabled = look.dehazeOn,
                        supportingText = "Dehaze in video and its viewfinder. Photos always use the look's own settings.",
                        testTag = tag("dehaze_in_video")) { set(look.copy(dehazeInVideo = it)) }
                    slider("Strength", look.dehaze * 100f, 0f, 100f, 0.5f, 1, d.dehaze * 100f, " %", tag("dehaze"),
                        enabled = look.dehazeOn) { set(look.copy(dehaze = it / 100f)) }
                    slider("Distance", look.dehazeDistance, 0f, 1f, 0.01f, 2, d.dehazeDistance, testTag = tag("dehaze_distance"),
                        enabled = look.dehazeOn) { set(look.copy(dehazeDistance = it)) }
                }
            }
            RextoneTab.Colour -> {
                when (colourPart) {
                    ColourPart.Balance -> SettingsGroup(title = "Colour balance") {
                        LookControlRow(look, ::set, LookControl.CbHueShift, "Hue shift", 0.5f, 1, "°", hueWheel,
                            hint = "Rotates every colour in the picture, keeping brightness and intensity.")
                        Hinted("vibrance", "Raises colour intensity mostly in dull colours, leaving already vivid ones alone.") {
                            slider("Vibrance", look.vibrance, -100f, 100f, 0.1f, 1, 0f, " %", tag("vibrance")) { set(look.copy(vibrance = it)) }
                        }
                        LookControlRow(look, ::set, LookControl.CbContrast, "Contrast", 0.1f, 1, " %",
                            hint = "Contrast in brightness around the Contrast gray fulcrum, with hue and colour intensity unchanged.")
                        Hinted("chroma", "Colour intensity with brightness unchanged. Strong values look vivid and can look synthetic.") {
                            slider("Chroma", look.chroma, -100f, 100f, 0.1f, 1, 0f, " %", tag("chroma")) { set(look.copy(chroma = it)) }
                        }
                        Hinted("saturation", "Like adding or removing white paint: lowering it turns red to pink instead of to grey.") {
                            slider("Saturation", look.saturation, -100f, 100f, 0.1f, 1, 0f, " %", tag("saturation")) { set(look.copy(saturation = it)) }
                        }
                        Hinted("brilliance", "Brightens or darkens in a perceptual way, much like exposure. Beyond about \u00b120 % it can produce artifacts.") {
                            slider("Brilliance", look.brilliance, -100f, 100f, 0.1f, 1, 0f, " %", tag("brilliance")) { set(look.copy(brilliance = it)) }
                        }
                    }
                    ColourPart.Limit -> SettingsGroup(title = "Scene colour limit") { SceneLimitRows(look, ::set) }
                    else -> Column(Modifier.fillMaxWidth()) {
                        RextoneSubChoices(colourPart.subs, colourSub, { lookEditorTag("colour_${colourPart.name.lowercase()}_${it}") }, { RextoneColourParts.changed(look, colourPart, it) }, onColourSub)
                        when (colourPart) {
                            ColourPart.Ranges -> if (colourSub == 3) ColorMaskRows(look, ::set) else ColorRangeRows(look, ::set, colourSub)
                            ColourPart.Ways -> {
                                var wheel by rememberSaveable { mutableStateOf(true) }
                                if (wheel) ColorWayWheel(look, ::set, colourSub) { wheel = false }
                                else ColorWayRows(look, ::set, colourSub) { wheel = true }
                            }
                            else -> {
                                var bars by rememberSaveable { mutableStateOf(true) }
                                if (bars && colourSub < 3) ColorEqualizerCurve(look, ::set, colourSub) { bars = false }
                                else ColorEqualizerRows(look, ::set, colourSub) { bars = true }
                            }
                        }
                    }
                }
            }
            RextoneTab.Curves -> {
                SettingsGroup(title = "Grading curves", description = "Luminance, red, green and blue curves in stops of scene light, applied before the tonemap.") {
                    val edited = listOf("Luminance", "Red", "Green", "Blue").filterIndexed { i, _ -> !look.curves.channel(i).all { it.x == it.y } }
                    SettingsRow("Edited", if (edited.isEmpty()) "No curve changed" else edited.joinToString(", "), testTag = tag("curves_summary"))
                    RextoneImportButton("Edit curves", tag("curves_edit"), onEditCurves, showPlus = false)
                }
            }
            RextoneTab.Film -> RextoneFilmContent(state, dispatch, filmPart, filmDetail, onFilmPart, onFilmDetail)
            RextoneTab.LookLut -> {
                SettingsGroup(title = "Look LUT") {
                    DropdownChoiceRow("Look LUT", look.lookLutId ?: "", listOf("") + screenLuts, { lutName(it) },
                        testTag = tag("look_lut")) { set(look.copy(lookLutId = it.ifEmpty { null })) }
                    RextoneImportButton("Import .cube LUT", tag("look_lut_import"), { importLut(false) })
                    if (look.lookLutId != null) {
                        slider("Strength", look.lookLutStrength * 100f, 0f, 100f, 0.5f, 1, 100f, " %", tag("look_lut_strength")) {
                            set(look.copy(lookLutStrength = it / 100f))
                        }
                    }
                }
            }
        }
    }
    }
}
