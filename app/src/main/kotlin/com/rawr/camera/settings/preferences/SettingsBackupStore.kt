package com.rawr.camera.settings.preferences

import android.content.Context
import android.net.Uri
import android.os.Build
import androidx.datastore.preferences.core.MutablePreferences
import androidx.datastore.preferences.core.Preferences
import androidx.datastore.preferences.core.booleanPreferencesKey
import androidx.datastore.preferences.core.floatPreferencesKey
import androidx.datastore.preferences.core.intPreferencesKey
import androidx.datastore.preferences.core.longPreferencesKey
import androidx.datastore.preferences.core.mutablePreferencesOf
import androidx.datastore.preferences.core.stringPreferencesKey
import com.rawr.camera.BuildConfig
import com.rawr.camera.settings.model.AgxLook
import com.rawr.camera.settings.model.ColorRenderProfile
import com.rawr.camera.settings.model.FilmPreset
import com.rawr.camera.settings.model.ImportedLutProfile
import com.rawr.camera.settings.model.SavedLook
import com.rawr.camera.settings.model.ImportedLutStage
import com.rawr.camera.settings.model.LensProfile
import com.rawr.camera.settings.model.SettingsValues
import java.io.File
import java.io.InputStream
import java.io.OutputStream
import java.io.ByteArrayOutputStream
import java.util.UUID
import com.rawr.camera.i18n.I18n
import com.rawr.camera.integration.DeviceLensDefaults
import com.rawr.camera.settings.model.effectiveLensProfiles
import java.util.zip.ZipEntry
import java.util.zip.ZipInputStream
import java.util.zip.ZipOutputStream
import org.json.JSONArray
import org.json.JSONObject

/**
 * Parts of a backup the user can include on export and apply on import. Settings go by the Settings page they
 * are edited on, never by photo or video: the first four sections are plain settings keys, and an older backup
 * lists them all as the single id "settings" (see [parse]). Lens and LUT profiles also carry files.
 */
enum class BackupSection(val id: String, val label: String, val description: String, val defaultOn: Boolean) {
    Interface("interface", "Interface", "Layout, overlays, Mem slots, language", true),
    Capture("capture", "Capture", "Capture, exposure and AE, OIS, Multiframe, DNG", true),
    Image("image", "Image & colour", "Current photo and video image settings and JPEG", true),
    Video("video", "Video encoder", "Resolution, frame rate, bitrate, codec, audio, log", true),
    Looks("looks", "Saved looks", "Looks you made or imported. A look that uses a LUT also needs LUT profiles. Reference pictures stay on the phone", true),
    LensProfiles("lens_profiles", "Lens profiles", "Your lenses and their camera profiles", true),
    /** The .cube files plus each profile's gamut/transfer/tone parameters and the selected LUTs. */
    Luts("luts", "LUT profiles", "Imported LUT files and their settings", false);

    /** True for the sections that are plain settings keys (everything but lens and LUT profiles). */
    val isSettings: Boolean get() = this != LensProfiles && this != Luts

    /** Lists of things you made or imported, which a restore can add to instead of replacing. */
    val isLibrary: Boolean get() = this == Looks || this == LensProfiles || this == Luts

    companion object {
        /** What an earlier version called "settings". */
        const val LEGACY_SETTINGS_ID = "settings"

        val settingsSections: Set<BackupSection> = entries.filter { it.isSettings }.toSet()
        val libraries: Set<BackupSection> = entries.filter { it.isLibrary }.toSet()

        private val lensKeys = setOf("lens_profiles")
        private val lutKeys = setOf("user_lut_profiles", "selected_user_lut_profile_id", "video_user_lut_profile_id")
        /** Looks you saved, their unsaved edits and which one is selected. */
        private val lookKeys = setOf(
            "agx_looks", "agx_drafts", "film_presets", "film_drafts", "selected_agx_look_id",
            "selected_film_preset_id", "video_agx_look_id", "look_library_v1", "active_look_id",
            "look_engine_look_v1", "experimental_look_engine_enabled"
        )
        private val interfaceKeys = setOf(
            "capture_control_arrangement", "capture_control_layout", "capture_active_scopes", "capture_armed_overlays",
            "capture_grid_mode", "capture_level_meter", "capture_overlay_mode", "capture_waveform_mode",
            "capture_false_color_manual", "capture_mem_slots", "capture_show_dcp_quick_select", "capture_mode_id",
            "false_color_preset_id", "peaking_sensitivity_id", "control_surface_style"
        )
        /** The Image pages: one set of controls for photo and for video, so the video copies sit here too. */
        private val imageKeys = setOf(
            "fcc_steps", "highlight_protection", "distortion_correction", "lens_shading_correction",
            "color_render_profile", "output_color_space_id", "transfer_function_id", "agx_preset", "agx_values",
            "auto_key_exposure", "capture_demosaic_algorithm", "film_sim_enabled", "film_sim_look",
            "video_agx_preset", "video_color_render_profile", "video_auto_key_exposure",
            "video_distortion_correction", "video_lens_shading"
        )
        private val imagePrefixes = listOf(
            "tone_", "local_tone_", "profile_tone_", "jpeg_", "defringe_", "denoise_", "dual_", "photo_",
            "video_denoise_", "video_defringe_", "video_fcc_", "video_highlight_"
        )
        /** Each tone mapper keeps its own tone controls: rec709Tone_blacks, agxTone_contrast and so on. */
        private val perMapperTone = Regex("[a-z0-9]+Tone_[A-Za-z]+")
        private val captureKeys = setOf(
            "photo_aspect_id", "anti_flicker", "exposure_step", "flash_mode", "self_timer", "location_tagging",
            "ois_enabled", "max_post_gain_id", "persistent_engine_enabled", "viewfinder_divisor",
            "auto_min_fps_id", "camera2_noise_model_enabled", "prototype_lens_variants"
        )
        private val capturePrefixes = listOf("capture_", "multiframe_", "experimental_")
        // Rawr 17U fork: the settings the fork keeps in this store, named so each has its section.
        private val forkInterfaceKeys = setOf("lens_bar_grouping", "lens_bar_size")
        private val forkImageKeys = setOf("look_by_lens", "shared_look")
        private val forkCaptureKeys = setOf("tele_zoom_mm")

        /** The section a key belongs to, or null when no rule names it (see [sectionOf]). */
        internal fun classify(key: String): BackupSection? = when {
            key in lensKeys -> LensProfiles
            key in lutKeys -> Luts
            key in lookKeys -> Looks
            key in interfaceKeys || key in forkInterfaceKeys -> Interface
            key in captureKeys || key in forkCaptureKeys -> Capture
            key in forkImageKeys -> Image
            key in imageKeys || imagePrefixes.any(key::startsWith) || perMapperTone.matches(key) -> Image
            key.startsWith("video_") -> Video
            capturePrefixes.any(key::startsWith) -> Capture
            else -> null
        }

        /** A key no rule names stays with Capture, so a new setting is never dropped from a backup. */
        internal fun sectionOf(key: String): BackupSection = classify(key) ?: Capture

        fun fromId(id: String): BackupSection? = entries.firstOrNull { it.id == id }

        /** The sections a manifest lists; the one id an earlier version wrote for all settings covers them all. */
        fun parse(ids: Collection<String>): Set<BackupSection> =
            ids.flatMap { if (it == LEGACY_SETTINGS_ID) settingsSections else listOfNotNull(fromId(it)) }.toSet()
    }
}

/** What the backup says about where it came from, for the restore dialog. */
class BackupInfo internal constructor(
    val format: Int,
    val appVersion: String?,
    val appBuildType: String?,
    val manufacturer: String?,
    val model: String?,
    val androidVersion: String?,
    val createdAtMs: Long?,
    /** False only when the backup names a phone and it is not this one. */
    val sameModel: Boolean,
    val lensProfileCount: Int?,
    val lutProfileCount: Int?
) {
    /** "vivo V2562", or null for a backup that does not say. */
    val deviceName: String?
        get() = listOfNotNull(manufacturer, model).filter { it.isNotBlank() }.joinToString(" ").ifBlank { null }
}

/** What [SettingsBackupStore.read] found, ready to apply once the user picks sections. */
class BackupContents internal constructor(
    val sections: Set<BackupSection>,
    internal val values: SettingsValues,
    internal val lutFiles: File,
    internal val dcpFiles: File,
    val info: BackupInfo = BackupInfo(1, null, null, null, null, null, null, true, null, null),
    /** The app language the backup carries (a code from [I18n]), if it has one. */
    val language: String? = null
)

/**
 * Backs up global settings, lens profiles and (opt-in) LUT profiles as a plain zip:
 *
 *   manifest.json   app version, device identity (no serials), creation time, included sections
 *   settings.json   each persisted key of the included sections as {"type": ..., "value": ...}
 *   luts/<name>     every .cube file a LUT profile references (LUT section only)
 *   dcp/<name>      every camera profile (.dcp) a lens references (lens profile section only)
 *
 * Import decodes the keys through the normal settings migrations, so a backup from an older
 * version imports like an upgrade, then applies only the sections the user picks. Device-local
 * state (save folder grant, last lens, GPU driver) is neither exported nor taken from a backup.
 */
class SettingsBackupStore(
    context: Context,
    private val defaults: SettingsValues,
    private val deviceLenses: () -> List<LensProfile> = { DeviceLensDefaults.lenses }
) {
    private val app = context.applicationContext
    private val repository = SettingsPreferencesRepository(app, defaults)

    /** [language] is the saved app language code; it travels with the Interface section. */
    fun export(
        values: SettingsValues,
        sections: Set<BackupSection>,
        output: java.io.OutputStream,
        language: String? = null
    ) {
        require(sections.isNotEmpty()) { "Nothing selected to back up" }
        val exported = if (BackupSection.LensProfiles in sections) {
            values.copy(lensProfiles = values.effectiveLensProfiles(deviceLensesIfNeeded(values)))
        } else values
        val settingsChosen = sections.filter { it.isSettings }.toSet()
        // Every settings section is listed under the one id earlier versions know, and then they can read the
        // file. Some of them they would reset to defaults, so that file asks for a newer version instead.
        val partial = settingsChosen.isNotEmpty() && settingsChosen != BackupSection.settingsSections
        ZipOutputStream(output.buffered()).use { zip ->
            zip.putNextEntry(ZipEntry(MANIFEST))
            zip.write(
                JSONObject()
                    .put("format", if (partial) FORMAT_VERSION else LEGACY_FORMAT)
                    .put("appVersion", BuildConfig.VERSION_NAME)
                    .put("appVersionCode", BuildConfig.VERSION_CODE)
                    .put("appBuildType", BuildConfig.BUILD_TYPE)
                    .put("appId", BuildConfig.APPLICATION_ID)
                    .put("manufacturer", Build.MANUFACTURER)
                    .put("brand", Build.BRAND)
                    .put("model", Build.MODEL)
                    .put("device", Build.DEVICE)
                    .put("product", Build.PRODUCT)
                    .put("androidVersion", Build.VERSION.RELEASE)
                    .put("sdk", Build.VERSION.SDK_INT)
                    .put("buildId", Build.ID)
                    .put("fingerprint", Build.FINGERPRINT)
                    .apply { if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) put("socModel", Build.SOC_MODEL) }
                    .put("createdAtMs", System.currentTimeMillis())
                    .put("sections", JSONArray(sections.map { it.id } +
                        (if (settingsChosen == BackupSection.settingsSections) listOf(BackupSection.LEGACY_SETTINGS_ID) else emptyList())))
                    .toString(2)
                    .toByteArray()
            )
            zip.closeEntry()
            zip.putNextEntry(ZipEntry(SETTINGS))
            val prefs = repository.encodeForBackup(exported)
            val settingsJson = encodePreferences(prefs) {
                it == SCHEMA_KEY || (!isDeviceLocal(it) && BackupSection.sectionOf(it) in sections)
            }
            if (BackupSection.Interface in sections) {
                language?.takeIf { it != I18n.CUSTOM }?.let {
                    settingsJson.put(LANGUAGE_KEY, JSONObject().put("type", "string").put("value", it))
                }
            }
            zip.write(settingsJson.toString(2).toByteArray())
            zip.closeEntry()
            // Rawr 17U fork: the fork's own preference files travel with Interface (ForkBackup).
            if (BackupSection.Interface in sections) ForkBackup.write(app, zip)
            if (BackupSection.LensProfiles in sections) {
                exported.lensProfiles.orEmpty().flatMap { it.image.availableDcps.map { dcp -> dcp.file } }.distinct().forEach { name ->
                    val file = File(File(app.filesDir, DcpFileStore.DIR), name)
                    require(file.isFile) { "Backup is incomplete: missing ${file.name}" }
                    zip.putNextEntry(ZipEntry(DCP_DIR + name))
                    file.inputStream().use { it.copyTo(zip) }
                    zip.closeEntry()
                }
            }
            if (BackupSection.Luts !in sections) return@use
            values.userLutProfiles
                .flatMap { it.stages }
                .map { it.relativePath }
                .distinct()
                .forEach { path ->
                    val file = File(app.filesDir, path)
                    require(file.isFile) { "Backup is incomplete: missing ${file.name}" }
                    zip.putNextEntry(ZipEntry(LUT_DIR + file.name))
                    file.inputStream().use { it.copyTo(zip) }
                    zip.closeEntry()
                }
        }
    }

    /** Reads and validates a backup; LUT files are staged until [prepare] or [discard]. */
    fun read(uri: Uri): BackupContents {
        var settingsJson: JSONObject? = null
        var sections: Set<BackupSection>? = null
        var manifestJson: JSONObject? = null
        val staging = File(app.cacheDir, "backup_restore_${UUID.randomUUID()}").apply { check(mkdirs()) }
        val dcpStaging = File(staging, "dcp").apply { check(mkdirs()) }
        try {
            app.contentResolver.openInputStream(uri).use { input ->
                requireNotNull(input) { "Unable to open backup" }
                ZipInputStream(input.buffered()).use { zip ->
                    var total = 0L
                    val names = mutableSetOf<String>()
                    while (true) {
                        val entry = zip.nextEntry ?: break
                        require(names.add(entry.name)) { "Duplicate backup entry: ${entry.name}" }
                        require(names.size <= 4096) { "Too many backup entries" }
                        fun copyEntry(out: OutputStream, limit: Long) {
                            total += copyBackupEntry(zip, out, minOf(limit, MAX_LUT_BYTES - total))
                        }
                        fun jsonEntry(): JSONObject {
                            val bytes = ByteArrayOutputStream()
                            copyEntry(bytes, MAX_JSON_BYTES)
                            return JSONObject(bytes.toString(Charsets.UTF_8.name()))
                        }
                        when {
                            entry.isDirectory -> copyEntry(OutputStream.nullOutputStream(), MAX_LUT_BYTES)
                            entry.name == MANIFEST -> {
                                val manifest = jsonEntry()
                                require(manifest.optInt("format") in 1..FORMAT_VERSION) {
                                    "Backup was made by a newer version of Rawr"
                                }
                                manifestJson = manifest
                                val ids = manifest.optJSONArray("sections")
                                sections = BackupSection.parse((0 until (ids?.length() ?: 0)).map { ids!!.getString(it) })
                            }

                            entry.name == SETTINGS -> {
                                settingsJson = jsonEntry()
                            }

                            entry.name.startsWith(LUT_DIR) -> {
                                val name = entry.name.removePrefix(LUT_DIR)
                                require(name.matches(SAFE_NAME) && name.endsWith(".cube", true)) { "Invalid LUT filename" }
                                val out = File(staging, name)
                                out.outputStream().use { copyEntry(it, MAX_CUBE_BYTES) }
                            }

                            entry.name.startsWith(DCP_DIR) -> {
                                val name = entry.name.removePrefix(DCP_DIR)
                                require(DcpFileStore.isFileName(name)) { "Invalid camera profile filename" }
                                val out = File(dcpStaging, name)
                                out.outputStream().use { copyEntry(it, DcpFileStore.MAX_BYTES.toLong()) }
                            }
                            // Rawr 17U fork: the fork's own preferences, kept until the restore (ForkBackup).
                            entry.name.startsWith(ForkBackup.DIR) -> {
                                val target = ForkBackup.stagedFile(staging, entry.name)
                                if (target == null) copyEntry(OutputStream.nullOutputStream(), MAX_LUT_BYTES)
                                else target.outputStream().use { copyEntry(it, MAX_CUBE_BYTES) }
                            }
                            else -> copyEntry(OutputStream.nullOutputStream(), MAX_LUT_BYTES)
                        }
                    }
                }
            }
            val found = requireNotNull(sections) { "Not a Rawr backup" }
            require(found.isNotEmpty()) { "Backup is empty" }
            val json = requireNotNull(settingsJson) { "Backup has no settings" }
            require(json.has(SCHEMA_KEY)) { "Backup has no settings schema" }
            require(json.getJSONObject(SCHEMA_KEY).getInt("value") >= 0) { "Invalid settings schema" }
            val foundSettings = found.filter { it.isSettings }
            if (foundSettings.isNotEmpty()) {
                val known = repository.encodeForBackup(defaults).asMap().keys.map { it.name }.toSet()
                require(json.keys().asSequence().any {
                    it != SCHEMA_KEY && !isDeviceLocal(it) &&
                        it in known && BackupSection.sectionOf(it) in foundSettings
                }) { "Backup has no settings values" }
            }
            if (BackupSection.Luts in found) require(json.has("user_lut_profiles")) { "Backup has no LUT profiles" }
            if (BackupSection.Luts in found) {
                LutProfileCodec.decodeBackup(json.getJSONObject("user_lut_profiles").getString("value"))
            }
            if (BackupSection.LensProfiles in found && json.has("lens_profiles")) {
                val raw = json.getJSONObject("lens_profiles").getString("value")
                LensProfileCodec.decodeBackup(raw)
            }
            val prefs = decodePreferences(json)
            val values =
                requireNotNull(repository.decodeBackup(prefs)) { "Backup was made by a newer version of Rawr" }
            val language = json.optJSONObject(LANGUAGE_KEY)?.takeIf { it.optString("type") == "string" }
                ?.optString("value")?.takeIf { BackupSection.Interface in found }
            return BackupContents(
                found, values, staging, dcpStaging,
                describe(manifestJson, values, found), language
            )
        } catch (t: Throwable) {
            staging.deleteRecursively()
            dcpStaging.deleteRecursively()
            throw t
        }
    }

    private fun describe(manifest: JSONObject?, values: SettingsValues, found: Set<BackupSection>): BackupInfo {
        fun text(name: String) = manifest?.optString(name)?.takeIf { it.isNotBlank() }
        val model = text("model")
        val device = text("device")
        return BackupInfo(
            format = manifest?.optInt("format", 1) ?: 1,
            appVersion = text("appVersion"),
            appBuildType = text("appBuildType"),
            manufacturer = text("manufacturer"),
            model = model,
            androidVersion = text("androidVersion"),
            createdAtMs = manifest?.optLong("createdAtMs", 0L)?.takeIf { it > 0 },
            // A backup that names no model (older apps did not) is treated as another phone: its lenses cannot be trusted.
            sameModel = model != null && model == Build.MODEL && (device == null || device == Build.DEVICE),
            lensProfileCount = if (BackupSection.LensProfiles in found) values.lensProfiles?.size else null,
            lutProfileCount = if (BackupSection.Luts in found) values.userLutProfiles.size else null
        )
    }

    private fun deviceLensesIfNeeded(values: SettingsValues): List<LensProfile> =
        if (values.lensProfiles == null) deviceLenses().also {
            require(it.isNotEmpty()) { "Device lens profiles are unavailable" }
        } else emptyList()

    /**
     * Installs LUTs under fresh names, so failed preparation cannot overwrite live assets.
     * The returned edit is applied to the latest settings by SettingsEditor.update.
     *
     * With [add], the libraries among [sections] (saved looks, lens profiles, LUT profiles) keep what is on the
     * phone and only take the backup's items that are not there yet; [current] is the phone's settings now.
     * Every other section replaces, as without [add].
     */
    fun prepare(
        contents: BackupContents,
        sections: Set<BackupSection>,
        add: Boolean = false,
        current: SettingsValues = defaults
    ): PreparedBackup {
        val chosen = sections intersect contents.sections
        require(chosen.isNotEmpty()) { "Nothing selected to restore" }
        val adding = add && chosen.any { it.isLibrary }
        val installed = mutableListOf<File>()
        val added = mutableMapOf<BackupSection, Int>()
        val skipped = mutableMapOf<BackupSection, Int>()
        var addedLooks = emptyList<AgxLook>()
        var addedFilms = emptyList<FilmPreset>()
        var addedLuts = emptyList<ImportedLutProfile>()
        var addedLenses = emptyList<LensProfile>()
        var addedEngineLooks = emptyList<SavedLook>()
        try {
            var backup = contents.values
            var lutIds = emptyMap<String, String>()
            if (BackupSection.Luts in chosen) {
                val wanted = if (adding) {
                    // The same LUT has another id on every phone, so compare what the files hold.
                    val result = LibraryMerge.luts(
                        backup.userLutProfiles, { stage -> stagedCubeKey(contents, stage) },
                        current.userLutProfiles, { stage -> installedCubeKey(stage) }
                    )
                    added[BackupSection.Luts] = result.added.size
                    skipped[BackupSection.Luts] = result.skipped
                    lutIds = result.idMap
                    result.added
                } else backup.userLutProfiles
                val paths = mutableMapOf<String, String>()
                val profiles = wanted.map { profile ->
                    require(profile.id.matches(SAFE_NAME)) { "Invalid LUT profile ID" }
                    profile.copy(stages = profile.stages.map { stage ->
                        val path = paths.getOrPut(stage.relativePath) {
                            val name = stage.relativePath.removePrefix("$LUT_FILES_PATH/")
                            require(stage.relativePath == "$LUT_FILES_PATH/$name" &&
                                name.matches(SAFE_NAME) && name.endsWith(".cube", true)) { "Invalid LUT path" }
                            val source = File(contents.lutFiles, name)
                            require(source.isFile) { "Backup is incomplete: missing $name" }
                            val normalized = source.bufferedReader().useLines { CubeNormalizer.normalize(it) }
                            val dir = File(app.filesDir, LUT_FILES_PATH).apply { check(mkdirs() || isDirectory) }
                            val target = File(dir, "${UUID.randomUUID()}.cube")
                            installed += target
                            target.outputStream().use { output ->
                                output.bufferedWriter().use { out ->
                                    normalized.forEach { out.write(it); out.newLine() }
                                    out.flush()
                                    output.fd.sync()
                                }
                            }
                            "$LUT_FILES_PATH/${target.name}"
                        }
                        stage.copy(relativePath = path)
                    })
                }
                if (adding) addedLuts = profiles else backup = backup.copy(userLutProfiles = profiles)
            }
            if (adding && BackupSection.Looks in chosen) {
                val agx = LibraryMerge.agxLooks(backup.agxLooks, current.agxLooks)
                val film = LibraryMerge.filmPresets(backup.filmPresets, current.filmPresets)
                // The backup's looks name LUTs by the ids they had there: move them to the ids they have here.
                val looks = LibraryMerge.looks(backup.lookLibrary.looks, current.lookLibrary, lutIds)
                addedLooks = agx.added
                addedFilms = film.added
                addedEngineLooks = looks.added
                added[BackupSection.Looks] = agx.added.size + film.added.size + looks.added.size
                skipped[BackupSection.Looks] = agx.skipped + film.skipped + looks.skipped
            }
            if (BackupSection.LensProfiles in chosen) {
                val lenses = if (adding) {
                    val mine = current.effectiveLensProfiles(deviceLensesIfNeeded(current))
                    val result = LibraryMerge.lenses(backup.lensProfiles.orEmpty(), mine, contents.info.sameModel)
                    added[BackupSection.LensProfiles] = result.added.size
                    skipped[BackupSection.LensProfiles] = result.skipped
                    result.added
                } else backup.lensProfiles
                // DCP names are content hashes; verify the archive before installing anything.
                lenses.orEmpty().flatMap { it.image.availableDcps }.forEach { dcp ->
                    val file = File(contents.dcpFiles, dcp.file)
                    require(DcpFileStore.isFileName(dcp.file) && file.isFile &&
                        file.length() <= DcpFileStore.MAX_BYTES &&
                        DcpFileStore.fileName(file.readBytes()) == dcp.file) {
                        "Backup has a missing or damaged camera profile: ${dcp.name}"
                    }
                }
                val restored = DcpFileStore(app).restore(contents.dcpFiles, lenses)
                require(restored == lenses) { "Backup contains an invalid camera profile" }
                if (adding) addedLenses = lenses.orEmpty()
            }
            // Rawr 17U fork: the fork's own preferences, with the Interface section (ForkBackup).
            if (BackupSection.Interface in chosen) ForkBackup.restore(app, contents.lutFiles, contents.info.sameModel)
            return PreparedBackup(
                backup, chosen, defaults, installed, repository, contents.language, deviceLenses,
                if (adding) Additions(addedLooks, addedFilms, addedLuts, addedLenses, addedEngineLooks) else null,
                RestoreReport(added, skipped)
            )
        } catch (t: Throwable) {
            installed.forEach { it.delete() }
            throw t
        } finally {
            discard(contents)
        }
    }

    /** A hash of what a staged .cube holds once normalised; unreadable files never match anything. */
    private fun stagedCubeKey(contents: BackupContents, stage: ImportedLutStage): String =
        cubeKey(File(contents.lutFiles, stage.relativePath.removePrefix("$LUT_FILES_PATH/")))

    private fun installedCubeKey(stage: ImportedLutStage): String = cubeKey(File(app.filesDir, stage.relativePath))

    private fun cubeKey(file: File): String = cubeContentKey(file)

    fun discard(contents: BackupContents) {
        contents.lutFiles.deleteRecursively()
        contents.dcpFiles.deleteRecursively()
    }

    private fun encodePreferences(p: Preferences, include: (String) -> Boolean): JSONObject {
        val json = JSONObject()
        p.asMap().toSortedMap(compareBy { it.name }).forEach { (key, value) ->
            if (!include(key.name)) return@forEach
            // A number a backup reader of an earlier version cannot type travels as text under another name,
            // which that version ignores, instead of failing the whole import.
            if (value is Long) {
                json.put(key.name + LONG_SUFFIX, JSONObject().put("type", "string").put("value", value.toString()))
                return@forEach
            }
            val type =
                when (value) {
                    is Boolean -> "boolean"
                    is Int -> "int"
                    is Float -> "float"
                    is String -> "string"
                    else -> error("Setting ${key.name} has a type a backup cannot hold")
                }
            json.put(key.name, JSONObject().put("type", type).put("value", value))
        }
        return json
    }

    private fun decodePreferences(json: JSONObject): Preferences {
        val p: MutablePreferences = mutablePreferencesOf()
        json.keys().forEach { name ->
            val entry = requireNotNull(json.optJSONObject(name)) { "Invalid backup preference: $name" }
            when (entry.optString("type")) {
                "boolean" -> p[booleanPreferencesKey(name)] = entry.getBoolean("value")
                "int" -> p[intPreferencesKey(name)] = entry.getInt("value")
                "float" -> p[floatPreferencesKey(name)] = entry.getDouble("value").toFloat()
                "string" ->
                    if (name.endsWith(LONG_SUFFIX)) {
                        val text = entry.getString("value")
                        p[longPreferencesKey(name.removeSuffix(LONG_SUFFIX))] =
                            requireNotNull(text.toLongOrNull()) { "Invalid backup preference: $name" }
                    } else p[stringPreferencesKey(name)] = entry.getString("value")
                else -> error("Unsupported backup preference type")
            }
        }
        return p
    }

    internal companion object {
        /** Written for every backup an earlier version can read in full. */
        const val LEGACY_FORMAT = 1
        /** Written for a backup of only some settings sections, which earlier versions would half reset. */
        const val FORMAT_VERSION = 2
        const val LANGUAGE_KEY = "app_language"
        const val MANIFEST = "manifest.json"
        const val SETTINGS = "settings.json"
        const val SCHEMA_KEY = "settings_schema_version"
        /** Added to the name of a Long setting, which is written as a string. */
        const val LONG_SUFFIX = ".long"
        /** Only meaningful on this phone (folder grant, lens, installed driver); never exported. */
        val DEVICE_LOCAL_KEYS = setOf("save_location_id", "last_lens_id", "rextone_references_v1")
        /** Debug switches stay on the phone they were set on, like the folder grant and the installed driver. */
        fun isDeviceLocal(key: String) = key in DEVICE_LOCAL_KEYS || key.startsWith("debug_")
        const val LUT_DIR = "luts/"
        const val DCP_DIR = "dcp/"
        const val LUT_FILES_PATH = "lut_profiles/files"
        const val MAX_JSON_BYTES = 8L * 1024L * 1024L
        const val MAX_CUBE_BYTES = 32L * 1024L * 1024L
        const val MAX_LUT_BYTES = 512L * 1024L * 1024L
        val SAFE_NAME = Regex("[A-Za-z0-9._-]+")
    }
}


/** A bounded copy checks before writing, including entries with unknown ZIP sizes. */
internal fun copyBackupEntry(input: InputStream, output: OutputStream, limit: Long): Long {
    var count = 0L
    val buffer = ByteArray(8192)
    while (true) {
        val size = input.read(buffer, 0, minOf(buffer.size.toLong(), limit - count + 1).toInt())
        if (size < 0) return count
        count += size
        require(count <= limit) { "Backup entry is too large" }
        output.write(buffer, 0, size)
    }
}

/** What a restore did to each library, for the message afterwards. Empty when nothing was added to. */
class RestoreReport internal constructor(
    val added: Map<BackupSection, Int>,
    val skipped: Map<BackupSection, Int>
) {
    val isEmpty: Boolean get() = added.isEmpty() && skipped.isEmpty()
}

/** The items a restore in add mode brings, ready to be appended to the latest settings. */
internal class Additions(
    val agxLooks: List<AgxLook>,
    val filmPresets: List<FilmPreset>,
    val luts: List<ImportedLutProfile>,
    val lenses: List<LensProfile>,
    /** The look engine's looks (the look library), with their LUT ids already moved to this phone's. */
    val looks: List<SavedLook> = emptyList()
)

class PreparedBackup internal constructor(
    private val backup: SettingsValues,
    private val chosen: Set<BackupSection>,
    private val defaults: SettingsValues,
    private val installed: List<File>,
    private val repository: SettingsPreferencesRepository,
    private val backupLanguage: String? = null,
    private val deviceLenses: () -> List<LensProfile> = { emptyList() },
    private val additions: Additions? = null,
    val report: RestoreReport = RestoreReport(emptyMap(), emptyMap())
) {
    /** The language to switch to after the restore, when the backup carries one and Interface is chosen. */
    val language: String? get() = backupLanguage.takeIf { BackupSection.Interface in chosen }

    /** Remove newly installed LUTs if publishing the settings fails. */
    fun discard() { installed.forEach { it.delete() } }

    /**
     * Puts the chosen sections of the backup over [current], key by key, so every other key keeps its value
     * (device-local keys always do). A key the backup has not got is removed, as it would be on a clean install.
     * In add mode the libraries are not replaced: their new items are appended to what [current] has.
     */
    fun merge(current: SettingsValues): SettingsValues {
        val replaced = if (additions != null) chosen.filterNot { it.isLibrary }.toSet() else chosen
        val now = repository.encodeForBackup(current).toMutablePreferences()
        val then = repository.encodeForBackup(backup).asMap()
        val keys = (now.asMap().keys + then.keys).filter {
            !SettingsBackupStore.isDeviceLocal(it.name) && it.name != SettingsBackupStore.SCHEMA_KEY &&
                BackupSection.sectionOf(it.name) in replaced
        }
        @Suppress("UNCHECKED_CAST")
        for (key in keys) {
            val value = then[key]
            if (value != null) now[key as Preferences.Key<Any>] = value else now.remove(key)
        }
        var next = repository.decodeBackup(now) ?: current
        if (additions != null) next = append(next, additions)
        if (chosen.any { it == BackupSection.Image || it == BackupSection.Luts }) {
            val ids = next.userLutProfiles.map { it.id }.toSet()
            if (next.selectedUserLutProfileId !in ids) next = next.copy(selectedUserLutProfileId = null)
            if (next.videoUserLutProfileId !in ids) next = next.copy(videoUserLutProfileId = null)
            if (next.colorRenderProfile == ColorRenderProfile.UserLut && next.selectedUserLutProfileId == null) {
                next = next.copy(colorRenderProfile = defaults.colorRenderProfile)
            }
            if (next.videoColorRenderProfile == ColorRenderProfile.UserLut && next.videoUserLutProfileId == null) {
                next = next.copy(videoColorRenderProfile = defaults.videoColorRenderProfile)
            }
        }
        return next
    }

    private fun append(values: SettingsValues, add: Additions): SettingsValues {
        var next = values
        if (BackupSection.Looks in chosen) {
            val agxIds = next.agxLooks.map { it.id }.toSet()
            val filmIds = next.filmPresets.map { it.id }.toSet()
            next = next.copy(
                agxLooks = next.agxLooks + add.agxLooks.filter { it.id !in agxIds },
                filmPresets = next.filmPresets + add.filmPresets.filter { it.id !in filmIds }
            )
            next = next.copy(lookLibrary = add.looks.fold(next.lookLibrary) { library, saved ->
                if (library.byId(saved.id) != null) library else library.add(saved.name, saved.look, saved.id)
            })
        }
        if (BackupSection.Luts in chosen && add.luts.isNotEmpty()) {
            val ids = next.userLutProfiles.map { it.id }.toSet()
            next = next.copy(userLutProfiles = next.userLutProfiles + add.luts.filter { it.id !in ids })
        }
        if (BackupSection.LensProfiles in chosen && add.lenses.isNotEmpty()) {
            // The phone's own lenses may be "the defaults": write them out before adding to them.
            val mine = next.effectiveLensProfiles(if (next.lensProfiles == null) deviceLenses() else emptyList())
            val names = mine.map { it.name }.toSet()
            next = next.copy(lensProfiles = mine + add.lenses.filter { it.name !in names })
        }
        return next
    }
}
