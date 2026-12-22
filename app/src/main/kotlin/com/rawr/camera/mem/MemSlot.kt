package com.rawr.camera.mem

import kotlin.math.roundToInt
import com.rawr.camera.i18n.tr
import com.rawr.camera.model.CameraCapabilities
import com.rawr.camera.model.CaptureOutputFormat
import com.rawr.camera.model.CaptureUiState
import com.rawr.camera.model.DiscreteExposureCapability
import com.rawr.camera.model.ExposureMode
import com.rawr.camera.model.FocusMode
import com.rawr.camera.model.RenderProfileQuickState
import com.rawr.camera.model.WhiteBalanceMode
import org.json.JSONObject

/**
 * One saved set of photo settings: what a MEM place holds. The lens is never saved, so a place applies to whichever
 * lens is in use; a value that lens does not have is replaced by the nearest one it has ([nearestId]).
 *
 * Exposure is kept as candidate ids, the same ids the capture screen requests, so two places are compared by what
 * they ask for and not by how a label happens to read on the lens or in the language in use.
 *
 * Idea by iG0Lka_ru; the first version of this model is Paulo Gonçalves's, from the 17U fork of Rawr.
 */
data class MemSlot(
    val name: String,
    val exposureMode: ExposureMode,
    val shutterId: String,
    val isoId: String,
    val evId: String,
    val wbMode: WhiteBalanceMode,
    val wbTempK: Int,
    val wbTint: Int,
    val focusMode: FocusMode,
    val mfNormalized: Float,
    val lookKey: String,
    val dng: Boolean,
    val jpeg: Boolean,
    /** Which auto exposure engine: Rawr's (true) or the device's (false); null leaves the engine as it is. */
    val rawrAe: Boolean? = null
) {
    fun toJson(): String = JSONObject().apply {
        put("name", name); put("exposureMode", exposureMode.name)
        put("shutterId", shutterId); put("isoId", isoId); put("evId", evId)
        put("wbMode", wbMode.name); put("wbTempK", wbTempK); put("wbTint", wbTint)
        put("focusMode", focusMode.name); put("mf", mfNormalized.toDouble())
        put("lookKey", lookKey); put("dng", dng); put("jpeg", jpeg)
        rawrAe?.let { put("rawrAe", it) }
    }.toString()

    /** Exposure and white balance, for a list line. */
    fun exposureLine(caps: CameraCapabilities): String {
        val shutter = labelOf(caps.shutter, shutterId, true)
        val iso = labelOf(caps.iso, isoId, true)
        val ev = labelOf(caps.ev, evId, false)
        val parts = mutableListOf<String>()
        when (exposureMode) {
            ExposureMode.Manual -> { parts += shutter; parts += "ISO $iso" }
            ExposureMode.ShutterPriority -> { parts += "S $shutter"; parts += "EV $ev" }
            ExposureMode.IsoPriority -> { parts += "I ISO $iso"; parts += "EV $ev" }
            ExposureMode.Auto -> { parts += "AUTO"; parts += "EV $ev" }
        }
        if (rawrAe != null && exposureMode != ExposureMode.Manual) parts += if (rawrAe) "RAWR AE" else "DEVICE AE"
        parts += when (wbMode) {
            WhiteBalanceMode.ManualTempTint ->
                "${wbTempK}K" + if (wbTint != 0) " ${if (wbTint > 0) "+" else ""}$wbTint" else ""
            WhiteBalanceMode.Auto -> "AWB"
            else -> wbMode.shortLabel
        }
        return parts.joinToString(" · ")
    }

    /** Focus, look and file, for a list line. [lookLabel] is the look's name as the capture screen shows it. */
    fun restLine(lookLabel: String): String = listOf(
        when (focusMode) { FocusMode.Mf -> "MF"; FocusMode.AfLock -> "AF-L"; FocusMode.Af -> "AF" },
        lookLabel.uppercase(),
        if (dng && jpeg) "DNG+J" else if (dng) "DNG" else "JPEG"
    ).joinToString(" · ")

    /** Every stored setting, for the full view of a slot: (name, value) pairs, in the order a person reads them. */
    fun details(caps: CameraCapabilities, lookLabel: String): List<Pair<String, String>> {
        val out = mutableListOf<Pair<String, String>>()
        out += tr("Exposure mode") to tr(
            when (exposureMode) {
                ExposureMode.Auto -> "Auto"
                ExposureMode.Manual -> "Manual"
                ExposureMode.ShutterPriority -> "Shutter priority"
                ExposureMode.IsoPriority -> "ISO priority"
            }
        )
        if (exposureMode == ExposureMode.Manual || exposureMode == ExposureMode.ShutterPriority)
            out += tr("Shutter") to labelOf(caps.shutter, shutterId, true)
        if (exposureMode == ExposureMode.Manual || exposureMode == ExposureMode.IsoPriority)
            out += "ISO" to labelOf(caps.iso, isoId, true)
        if (exposureMode != ExposureMode.Manual) out += "EV" to labelOf(caps.ev, evId, false)
        if (rawrAe != null && exposureMode != ExposureMode.Manual) out += tr("AE engine") to if (rawrAe) "Rawr AE" else tr("Device AE")
        out += tr("White balance") to when (wbMode) {
            WhiteBalanceMode.ManualTempTint -> "${wbTempK}K · ${tr("Tint")} ${if (wbTint > 0) "+" else ""}$wbTint"
            WhiteBalanceMode.Auto -> tr("Auto")
            else -> wbMode.shortLabel
        }
        out += tr("Focus") to when (focusMode) {
            FocusMode.Af -> tr("Autofocus")
            FocusMode.AfLock -> tr("AF lock")
            FocusMode.Mf -> "${tr("Manual focus")} ${(mfNormalized * 100).roundToInt()}%"
        }
        out += tr("Look") to lookLabel
        out += tr("File") to if (dng && jpeg) "DNG + JPEG" else if (dng) "DNG" else "JPEG"
        return out
    }

    companion object {
        fun fromJson(text: String): MemSlot? = runCatching {
            val o = JSONObject(text)
            val mf = o.getDouble("mf").also { require(it.isFinite()) }
            MemSlot(
                capName(o.optString("name")), ExposureMode.valueOf(o.getString("exposureMode")),
                o.getString("shutterId"), o.getString("isoId"), o.getString("evId"),
                WhiteBalanceMode.valueOf(o.getString("wbMode")),
                o.getInt("wbTempK").coerceIn(WhiteBalanceMode.TEMP_MIN_K, WhiteBalanceMode.TEMP_MAX_K),
                o.getInt("wbTint").coerceIn(WhiteBalanceMode.TINT_MIN, WhiteBalanceMode.TINT_MAX),
                FocusMode.valueOf(o.getString("focusMode")), mf.toFloat().coerceIn(0f, 1f),
                o.getString("lookKey"), o.getBoolean("dng"), o.getBoolean("jpeg"),
                if (o.has("rawrAe")) o.getBoolean("rawrAe") else null
            )
        }.getOrNull()

        /** The settings in use now, as a place named [name]; [rawrAe] is whether Rawr's auto exposure is on. */
        fun capture(state: CaptureUiState, looks: RenderProfileQuickState, rawrAe: Boolean, name: String): MemSlot {
            val c = state.exposureControl
            val format = CaptureOutputFormat.from(state.dngEnabled, state.jpegEnabled)
            return MemSlot(
                name = capName(name.trim()),
                exposureMode = c.mode,
                shutterId = c.requestedShutterId, isoId = c.requestedIsoId, evId = c.requestedEvId,
                wbMode = state.whiteBalanceMode, wbTempK = state.whiteBalanceTemperatureK, wbTint = state.whiteBalanceTint,
                focusMode = state.focus.mode, mfNormalized = state.focus.mfNormalized,
                lookKey = looks.selectedId.key,
                dng = format.dng, jpeg = format.jpeg,
                rawrAe = rawrAe
            )
        }

        const val NAME_MAX = 8

        /** The places as saved in the settings (and so in a backup); null when every place is empty. */
        fun encodeAll(slots: List<MemSlot?>): String? =
            if (slots.all { it == null }) null else org.json.JSONArray(slots.map { it?.toJson() ?: "" }).toString()

        /** The places from [encodeAll]'s text; anything unreadable is an empty place. */
        fun decodeAll(text: String?): List<MemSlot?> {
            val array = runCatching { org.json.JSONArray(text.orEmpty()) }.getOrNull() ?: return emptyList()
            return List(minOf(array.length(), MemStore.COUNT)) { i -> array.optString(i).takeIf { it.isNotEmpty() }?.let(::fromJson) }
        }

        /** [text] cut to [NAME_MAX] characters, never inside an emoji or other pair of code units. */
        fun capName(text: String): String =
            if (text.codePointCount(0, text.length) <= NAME_MAX) text else text.substring(0, text.offsetByCodePoints(0, NAME_MAX))

        /** What a typed name becomes: capitals, no longer than [NAME_MAX]. */
        fun cleanName(text: String): String = capName(text.uppercase())

        private fun labelOf(cap: DiscreteExposureCapability, id: String, log: Boolean): String =
            nearestId(cap, id, log)?.let { cap.candidate(it)?.displayLabel } ?: "—"

        /**
         * The id of the candidate nearest to [id] on this lens ("iso:200", "ss:8000000", "ev:-3"): [id] itself when the
         * lens has it, else the candidate of the same kind closest in value ([log]: closest in stops).
         */
        fun nearestId(cap: DiscreteExposureCapability, id: String, log: Boolean): String? {
            if (cap.candidate(id) != null) return id
            val prefix = id.substringBefore(':', "")
            val want = id.substringAfter(':', "").toDoubleOrNull() ?: return null
            return cap.candidates.filter { it.id.substringBefore(':', "") == prefix }
                .mapNotNull { c -> c.id.substringAfter(':', "").toDoubleOrNull()?.let { c.id to it } }
                .minByOrNull { (_, v) ->
                    if (log && v > 0 && want > 0) kotlin.math.abs(kotlin.math.ln(v / want)) else kotlin.math.abs(v - want)
                }?.first
        }
    }
}
