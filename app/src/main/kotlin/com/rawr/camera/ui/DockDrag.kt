package com.rawr.camera.ui

import android.content.Context
import androidx.compose.animation.core.Animatable
import androidx.compose.animation.core.VectorConverter
import androidx.compose.animation.core.tween
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Matrix
import androidx.compose.ui.graphics.drawscope.withTransform
import androidx.compose.ui.graphics.layer.GraphicsLayer
import androidx.compose.ui.graphics.layer.drawLayer
import androidx.compose.ui.layout.LayoutCoordinates
import androidx.compose.ui.layout.onGloballyPositioned
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.toSize

/**
 * Rawr 17U fork (Paulo, Dec 28: "the drag is super laggy and imprecise"): a key dragged with EDIT. It is lifted over the
 * whole screen and follows the finger; the others slide aside to open its place, only drawn there; the rows are laid
 * out again and the order saved once, when it is let go. The option keys can also go to the other option row. It used to
 * swap places, lay the row out and save at every step.
 */
internal object DockDrag {
    /** Where the keys of each row are, and their order there, while EDIT is on. */
    val cells = HashMap<String, LayoutCoordinates>()
    val rows = HashMap<String, List<String>>()

    /** [slots]: the row's keys, and [otherSlots] the other option row's, in the dragged key's own coordinates. */
    class Drag(
        val mode: String, val row: String, val id: String, val at: LayoutCoordinates, val layer: GraphicsLayer, val size: Size,
        val ids: List<String>, val slots: List<Rect>, val otherRow: String, val otherIds: List<String>, val otherSlots: List<Rect>
    ) {
        val from = ids.indexOf(id)
        val centre = Offset(size.width / 2f, size.height / 2f)
    }

    var active by mutableStateOf<Drag?>(null)
        private set
    /** How far the key is from its place; read only where it is drawn. */
    var delta by mutableStateOf(Offset.Zero)
        private set
    private var targetRow by mutableStateOf("")
    private var target by mutableIntStateOf(0)
    private var settling = false

    fun key(row: String, id: String) = "$row:$id"

    fun start(mode: String, row: String, id: String, layer: GraphicsLayer): Boolean {
        val at = cells[key(row, id)]?.takeIf { it.isAttached } ?: return false
        if (active != null) return false
        fun slots(r: String): Pair<List<String>, List<Rect>> = rows[r].orEmpty().mapNotNull { i ->
            cells[key(r, i)]?.takeIf { it.isAttached }?.let { c ->
                i to Rect(at.localPositionOf(c, Offset.Zero), at.localPositionOf(c, Offset(c.size.width.toFloat(), c.size.height.toFloat())))
            }
        }.unzip()
        val (ids, own) = slots(row)
        if (id !in ids) return false
        val other = if (row == "opt1") "opt2" else if (row == "opt2") "opt1" else ""
        val (otherIds, others) = if (other.isEmpty()) emptyList<String>() to emptyList() else slots(other)
        delta = Offset.Zero
        targetRow = row
        target = ids.indexOf(id)
        active = Drag(mode, row, id, at, layer, at.size.toSize(), ids, own, other, otherIds, others)
        return true
    }

    /** The finger moved; true when the key's place changed. */
    fun by(amount: Offset): Boolean {
        val d = active ?: return false
        if (settling) return false
        delta += amount
        val point = d.centre + delta
        val near = DragSlots.nearest(d.slots, point)
        val nearOther = DragSlots.nearest(d.otherSlots, point)
        val crosses = nearOther >= 0 &&
            DragSlots.distance(d.otherSlots[nearOther], point) < DragSlots.distance(d.slots[near], point)
        val row = if (crosses) d.otherRow else d.row
        val place = if (crosses) DragSlots.insertion(d.otherSlots, point) else near
        val changed = row != targetRow || place != target
        targetRow = row
        target = place
        return changed
    }

    /** How far aside the key [id] of [row] is drawn. */
    fun shift(row: String, id: String, gap: Float): Offset {
        val d = active ?: return Offset.Zero
        if (id == d.id) return Offset.Zero
        if (row == d.row && targetRow == d.row) return d.ids.indexOf(id).let { if (it < 0) Offset.Zero else DragSlots.shift(d.slots, d.from, target, it) }
        if (row == d.otherRow && targetRow == d.otherRow) return d.otherIds.indexOf(id).let {
            if (it < 0) Offset.Zero else DragSlots.along(d.otherSlots) * (if (it < target) -gap else gap)
        }
        return Offset.Zero
    }

    /** Let go: the key slides into its place, then the rows take the new order. */
    suspend fun drop(context: Context) {
        val d = active ?: return
        settling = true
        try {
            val end = if (targetRow == d.row) DragSlots.landing(d.slots, d.from, target)
                else DragSlots.insertionPoint(d.otherSlots, target) - d.centre
            Animatable(delta, Offset.VectorConverter).animateTo(end, tween(110)) { delta = value }
            if (targetRow != d.row) DockLayout.moveToRow(context, d.mode, d.id, d.row, d.ids - d.id, d.otherRow,
                d.otherIds.toMutableList().apply { add(target.coerceIn(0, size), d.id) })
            else if (target != d.from) DockLayout.place(context, d.mode, d.row, d.ids.toMutableList().apply { add(target, removeAt(d.from)) })
        } finally {
            settling = false
            active = null
        }
    }

    fun cancel() { if (!settling) active = null }

    /** The key [id] of [row] is gone from the screen. */
    fun forget(row: String, id: String) {
        cells.remove(key(row, id))
        active?.let { if (it.row == row && it.id == id) { settling = false; active = null } }
    }
}

/** The places of a row's keys, whichever way it runs and however wide they are. */
internal object DragSlots {
    fun distance(slot: Rect, p: Offset): Float = (slot.center - p).getDistance()

    fun nearest(slots: List<Rect>, p: Offset): Int = slots.indices.minByOrNull { distance(slots[it], p) } ?: -1

    /** The direction the row runs in. */
    fun along(slots: List<Rect>): Offset {
        if (slots.size < 2) return Offset(1f, 0f)
        val d = slots[1].center - slots[0].center
        return if (d.getDistance() < 1f) Offset(1f, 0f) else d / d.getDistance()
    }

    /** Between which of another row's keys: before the one with this number. */
    fun insertion(slots: List<Rect>, p: Offset): Int {
        val near = nearest(slots, p)
        if (near < 0) return 0
        val a = along(slots)
        val beyond = (p - slots[near].center).let { it.x * a.x + it.y * a.y } > 0f
        return if (beyond) near + 1 else near
    }

    fun insertionPoint(slots: List<Rect>, place: Int): Offset {
        if (slots.isEmpty()) return Offset.Zero
        val a = along(slots)
        fun end(r: Rect, side: Float) = r.center + Offset(a.x * r.width / 2f, a.y * r.height / 2f) * side
        return when {
            place <= 0 -> end(slots.first(), -1f)
            place > slots.lastIndex -> end(slots.last(), 1f)
            else -> (slots[place - 1].center + slots[place].center) / 2f
        }
    }

    private fun oneLine(slots: List<Rect>) = slots.all { kotlin.math.abs(it.center.y - slots[0].center.y) < 1f }

    /** How far the key at [i] moves aside while the one at [from] is held over [to]. */
    fun shift(slots: List<Rect>, from: Int, to: Int, i: Int): Offset {
        val later = i in (from + 1)..to
        if (!later && i !in to until from) return Offset.Zero
        val next = if (later) i - 1 else i + 1
        // On more than one line (the values beside the picture) each takes its neighbour's place.
        if (!oneLine(slots)) return slots[next].center - slots[i].center
        val rightwards = along(slots).x > 0f
        val first = if (later) from + 1 else from - 1
        return Offset(if (later == rightwards) slots[from].left - slots[first].left else slots[from].right - slots[first].right, 0f)
    }

    /** From its place to the one it is let go over. */
    fun landing(slots: List<Rect>, from: Int, to: Int): Offset {
        if (from == to) return Offset.Zero
        if (!oneLine(slots)) return slots[to].center - slots[from].center
        val rightwards = along(slots).x > 0f
        return Offset(if ((to > from) == rightwards) slots[to].right - slots[from].right else slots[to].left - slots[from].left, 0f)
    }
}

/** The lifted key, over everything on the capture screen and a little larger. It takes no touches. */
@Composable
internal fun DockDragOverlay() {
    if (!DockLayout.on || !DockLayout.editing) return
    val here = remember { arrayOfNulls<LayoutCoordinates>(1) }
    val matrix = remember { Matrix() }
    Canvas(Modifier.fillMaxSize().onGloballyPositioned { here[0] = it }) {
        val d = DockDrag.active ?: return@Canvas
        val to = here[0]?.takeIf { it.isAttached } ?: return@Canvas
        if (!d.at.isAttached) return@Canvas
        val moved = DockDrag.delta
        matrix.reset()
        to.transformFrom(d.at, matrix)
        withTransform({
            transform(matrix)
            translate(moved.x, moved.y)
            scale(1.1f, 1.1f, d.centre)
        }) {
            drawRoundRect(Color.Black.copy(alpha = .45f), Offset(-2.dp.toPx(), 1.dp.toPx()),
                Size(d.size.width + 4.dp.toPx(), d.size.height + 4.dp.toPx()), CornerRadius(11.dp.toPx()))
            drawRoundRect(Color(0xFF26272B), Offset.Zero, d.size, CornerRadius(9.dp.toPx()))
            drawLayer(d.layer)
        }
    }
}
