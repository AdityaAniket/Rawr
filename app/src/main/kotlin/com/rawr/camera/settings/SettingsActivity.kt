package com.rawr.camera.settings

import android.Manifest
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.os.Bundle
import android.provider.DocumentsContract
import android.widget.Toast
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.activity.viewModels
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.core.content.ContextCompat
import androidx.core.net.toUri
import com.rawr.camera.MainActivity
import com.rawr.camera.i18n.I18n
import com.rawr.camera.i18n.tr
import com.rawr.camera.settings.architecture.ImportLutStage
import com.rawr.camera.settings.architecture.OpenLensEditor
import com.rawr.camera.settings.architecture.OpenSection
import com.rawr.camera.settings.architecture.SetChoice
import com.rawr.camera.settings.architecture.SetCustomGpuDriverInstalled
import com.rawr.camera.settings.architecture.SetSaveLocationTree
import com.rawr.camera.settings.model.ChoiceSelectorKind
import com.rawr.camera.settings.model.SettingsSection
import com.rawr.camera.settings.preferences.BackupSection
import com.rawr.camera.settings.preferences.GpuDriverFileStore
import com.rawr.camera.settings.preferences.LutProfileFileStore
import com.rawr.camera.settings.preferences.PreparedBackup
import com.rawr.camera.settings.ui.AndroidLensHardware
import com.rawr.camera.settings.ui.BackupDialog
import com.rawr.camera.settings.ui.BackupDialogRequest
import com.rawr.camera.settings.ui.SettingsRoute
import com.rawr.camera.storage.PickFile
import com.rawr.camera.storage.launchPicker
import com.rawr.camera.ui.CaptureTheme
import java.time.LocalDateTime
import java.time.format.DateTimeFormatter

class SettingsActivity : ComponentActivity() {
    private val viewModel: SettingsViewModel by viewModels()
    private var pendingLutTargetProfileId: String? = null
    private val notificationPermissionLauncher =
        registerForActivityResult(ActivityResultContracts.RequestPermission()) { granted ->
            if (!granted) {
                Toast
                    .makeText(
                        this,
                        "Allow notifications to see ZSL background-save completion",
                        Toast.LENGTH_LONG
                    ).show()
            }
        }
    private val saveDirectoryPicker =
        registerForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
            if (uri != null) {
                val flags = Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION
                runCatching { contentResolver.takePersistableUriPermission(uri, flags) }
                    .onSuccess { viewModel.controller.dispatch(SetSaveLocationTree(uri.toString())) }
                    .onFailure {
                        Toast
                            .makeText(
                                this,
                                it.message ?: "Unable to use selected folder",
                                Toast.LENGTH_LONG
                            ).show()
                    }
            }
        }
    private val gpuDriverPicker =
        registerForActivityResult(PickFile()) { uri ->
            if (uri != null) {
                runCatching { GpuDriverFileStore(this).importZip(uri) }
                    .onSuccess { viewModel.controller.dispatch(SetCustomGpuDriverInstalled(it.displayName)) }
                    .onFailure {
                        Toast
                            .makeText(
                                this,
                                it.message ?: "Unable to import GPU driver",
                                Toast.LENGTH_LONG
                            ).show()
                    }
            }
        }
    private val lutPicker =
        registerForActivityResult(PickFile()) { uri ->
            if (uri != null) {
                runCatching { LutProfileFileStore(this).importCube(uri) }
                    .onSuccess { viewModel.controller.dispatch(ImportLutStage(pendingLutTargetProfileId, it)) }
                    .onFailure { Toast.makeText(this, it.message ?: "Unable to import LUT", Toast.LENGTH_LONG).show() }
            }
            pendingLutTargetProfileId = null
        }

    /** The backup dialog on show, if any; drawn over Settings in [setContent]. */
    private var backupDialog by mutableStateOf<BackupDialogRequest?>(null)
    /** Title and details of a finished restore that has more to say than a toast can show. */
    private var restoreNotice by mutableStateOf<Pair<String, String>?>(null)

    private val backupExportSelection = BackupExportSelection()
    private val backupExportFolderPicker =
        registerForActivityResult(ActivityResultContracts.OpenDocumentTree()) { tree ->
            val sections = backupExportSelection.take()
            if (tree != null && sections != null) exportBackup(tree, sections)
        }

    private val diagnosticsFolderPicker =
        registerForActivityResult(ActivityResultContracts.OpenDocumentTree()) { tree ->
            if (tree != null) exportDiagnosticsBundle(tree)
        }

    private val backupImportPicker =
        registerForActivityResult(PickFile()) { uri ->
            if (uri != null) confirmRestore(displayNameOf(uri), uri)
        }

    private val lensHardware by lazy { AndroidLensHardware(this) }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        com.rawr.camera.i18n.I18n.init(this) // Rawr 17U fork: UI language
        com.rawr.camera.integration.GripSettings.load(this) // Rawr 17U fork: Photography Kit page
        com.rawr.camera.video.VideoCodecSettings.load(this) // Rawr 17U fork: Video > Codec
        backupExportSelection.restore(savedInstanceState)
        enableEdgeToEdge()
        if (savedInstanceState == null) {
            runCatching { SettingsSection.valueOf(intent.getStringExtra(EXTRA_SECTION) ?: "") }
                .getOrNull()
                ?.let { viewModel.controller.dispatch(OpenSection(it)) }
            // A lens editor opens over its section, so back returns to the lens list.
            intent.getStringExtra(EXTRA_LENS)?.takeIf { it.isNotBlank() }?.let { lens ->
                viewModel.controller.dispatch(OpenSection(SettingsSection.Lens))
                viewModel.controller.dispatch(OpenLensEditor(lens))
            }
        }
        setContent {
            CaptureTheme {
                SettingsRoute(
                    viewModel.controller,
                    onExitSettings = ::returnToCapture,
                    onImportLut = ::pickLut,
                    onImportGpuDriver = ::pickGpuDriver,
                    onPickSaveDirectory = ::pickSaveDirectory,
                    onExportDiagnosticsBundle = { launchFolderPicker(diagnosticsFolderPicker) },
                    onExportBackup = ::chooseExportSections,
                    onImportBackup = ::pickBackup,
                    onRequestSaveNotificationPermission = ::requestSaveNotificationPermission,
                    lensHardware = lensHardware
                )
                backupDialog?.let { request -> BackupDialog(request) { backupDialog = null } }
                // A toast shows two lines at most, which cut the "skipped" part off; the result gets a dialog.
                restoreNotice?.let { notice ->
                    androidx.compose.material3.AlertDialog(
                        onDismissRequest = { restoreNotice = null },
                        title = { androidx.compose.material3.Text(notice.first) },
                        text = { androidx.compose.material3.Text(notice.second) },
                        confirmButton = {
                            androidx.compose.material3.TextButton(onClick = { restoreNotice = null }) {
                                androidx.compose.material3.Text(tr("OK"))
                            }
                        }
                    )
                }
            }
        }
    }

    override fun onSaveInstanceState(outState: Bundle) {
        backupExportSelection.save(outState)
        super.onSaveInstanceState(outState)
    }

    override fun onDestroy() {
        // A dialog still open is lost with the activity (rotation, theme change): let go of the staged backup.
        backupDialog?.let { request ->
            backupDialog = null
            request.onCancel()
        }
        super.onDestroy()
    }

    override fun onResume() {
        super.onResume()
        validateSaveLocationGrant()
    }

    /**
     * The system can revoke a persisted tree grant out from under us (Vivo
     * cleaner, OS update, reinstall). Detect that and fall back to the
     * MediaStore default so captures keep working; the user can re-pick.
     */
    private fun validateSaveLocationGrant() {
        val id = viewModel.controller.state.value.values.saveLocationId
        if (!id.startsWith("storage.tree:")) return
        val treeUri =
            runCatching {
                id.removePrefix("storage.tree:").toUri()
            }.getOrNull() ?: return
        val granted =
            contentResolver.persistedUriPermissions.any {
                it.uri == treeUri && it.isWritePermission
            }
        if (!granted) {
            viewModel.controller.dispatch(SetChoice(ChoiceSelectorKind.SaveLocation, "storage.dcim_camera"))
            Toast
                .makeText(
                    this,
                    "Save folder access was revoked, reset to DCIM/Camera. Tap Save Location to choose again.",
                    Toast.LENGTH_LONG
                ).show()
        }
    }

    private fun requestSaveNotificationPermission() {
        if (ContextCompat.checkSelfPermission(this, Manifest.permission.POST_NOTIFICATIONS) ==
            PackageManager.PERMISSION_GRANTED
        ) {
            return
        }
        notificationPermissionLauncher.launch(Manifest.permission.POST_NOTIFICATIONS)
    }

    private fun exportDiagnosticsBundle(tree: android.net.Uri) {
        val stamp = LocalDateTime.now().format(DateTimeFormatter.ofPattern("yyyyMMdd_HHmmss"))
        Thread({
            val result =
                runCatching {
                    com.rawr.camera.storage
                        .ArtifactDiagnosticExporter(this)
                        .exportDiagnosticsBundle(tree, stamp)
                }
            runOnUiThread {
                Toast
                    .makeText(
                        this,
                        result.fold(
                            { "Diagnostic bundle saved: $it" },
                            { it.message ?: "Unable to export diagnostic bundle" }
                        ),
                        Toast.LENGTH_LONG
                    ).show()
            }
        }, "rawr-diagnostics-export").start()
    }

    private fun launchFolderPicker(launcher: androidx.activity.result.ActivityResultLauncher<android.net.Uri?>) {
        try {
            launcher.launch(null)
        } catch (_: android.content.ActivityNotFoundException) {
            Toast.makeText(this, "No folder picker available. Enable the system Files app.", Toast.LENGTH_LONG).show()
        }
    }

    /** Shows the backup dialog (the app's own, in [setContent]); [restoring] adds the "add to mine" switch. */
    private fun chooseSections(
        title: String,
        action: String,
        offered: List<BackupSection>,
        summary: List<String> = emptyList(),
        subtitle: String? = null,
        isOn: (BackupSection) -> Boolean = { it.defaultOn },
        restoring: Boolean = false,
        onCancel: () -> Unit = {},
        onChosen: (Set<BackupSection>, Boolean) -> Unit
    ) {
        // Only a restore can add to what is on the phone, and only a restore replaces anything.
        backupDialog = BackupDialogRequest(
            title, subtitle, action, offered, summary, isOn, restoring, restoring, onCancel, onChosen
        )
    }

    private fun chooseExportSections() {
        chooseSections(tr("Export backup"), tr("Choose folder"), BackupSection.entries) { sections, _ ->
            backupExportSelection.sections = sections
            launchFolderPicker(backupExportFolderPicker)
        }
    }

    private fun exportBackup(tree: android.net.Uri, sections: Set<BackupSection>) {
        val values = viewModel.editor.state.value
        val stamp = LocalDateTime.now().format(DateTimeFormatter.ofPattern("yyyyMMdd_HHmmss"))
        val displayName = "RAWR_backup_$stamp.zip"
        Thread({
            val result =
                runCatching {
                    val parent =
                        DocumentsContract.buildDocumentUriUsingTree(tree, DocumentsContract.getTreeDocumentId(tree))
                    val target =
                        checkNotNull(
                            DocumentsContract.createDocument(contentResolver, parent, "application/zip", displayName)
                        ) { "Unable to create backup file" }
                    try {
                        contentResolver.openOutputStream(target, "wt")!!.use { viewModel.backupStore.export(values, sections, it, I18n.language) }
                    } catch (t: Throwable) {
                        runCatching { DocumentsContract.deleteDocument(contentResolver, target) }
                        throw t
                    }
                }
            runOnUiThread {
                Toast
                    .makeText(
                        this,
                        result.fold({ "Backup saved: $displayName" }, { it.message ?: "Unable to export backup" }),
                        Toast.LENGTH_LONG
                    ).show()
            }
        }, "rawr-backup-export").start()
    }

    /** Opens the system file picker on the backup zip itself, no folder step. */
    private fun pickBackup() {
        backupImportPicker.launchPicker(this, arrayOf("application/zip", "application/x-zip-compressed", "application/octet-stream"))
    }

    private fun displayNameOf(uri: android.net.Uri): String =
        runCatching {
            contentResolver.query(uri, arrayOf(android.provider.OpenableColumns.DISPLAY_NAME), null, null, null)?.use {
                if (it.moveToFirst()) it.getString(0) else null
            }
        }.getOrNull() ?: uri.lastPathSegment?.substringAfterLast('/') ?: "backup"

    private fun confirmRestore(name: String, uri: android.net.Uri) {
        val store = viewModel.backupStore
        Thread({
            val read = runCatching { store.read(uri) }
            runOnUiThread {
                val contents =
                    read.getOrElse {
                        Toast.makeText(this, it.message ?: "Unable to read backup", Toast.LENGTH_LONG).show()
                        return@runOnUiThread
                    }
                if (isFinishing || isDestroyed) {
                    store.discard(contents)
                    return@runOnUiThread
                }
                val info = contents.info
                chooseSections(
                    tr("Restore"),
                    tr("Restore"),
                    BackupSection.entries.filter { it in contents.sections },
                    summary = backupSummary(info, ::tr) { java.text.DateFormat.getDateTimeInstance(
                        java.text.DateFormat.MEDIUM, java.text.DateFormat.SHORT).format(java.util.Date(it)) },
                    subtitle = name,
                    isOn = { restoreDefault(it, info) },
                    restoring = true,
                    onCancel = { store.discard(contents) }
                ) { sections, add ->
                    Thread({
                        // LUT files are installed here, off the main thread.
                        var prepared: PreparedBackup? = null
                        val result = runCatching {
                            val restored = store.prepare(contents, sections, add, viewModel.editor.state.value)
                            prepared = restored
                            kotlinx.coroutines.runBlocking {
                                viewModel.editor.updateAndAwaitPersistence(restored::merge)
                            }
                            restored
                        }
                        // LUT files installed for a restore that then failed would stay on the phone for good.
                        result.onFailure { prepared?.discard() }
                        runOnUiThread {
                            result.onSuccess { restored ->
                                val language = restored.language
                                // A language this version does not offer (or an imported file) is left alone.
                                if (language != null && language != I18n.CUSTOM && language in I18n.choices(this)) {
                                    I18n.select(this, language)
                                }
                                val now = viewModel.editor.state.value
                                val needLut = now.lookLibrary.looks
                                    .filter { it.look.missingLutIds(now.userLutProfiles.map { p -> p.id }).isNotEmpty() }.map { it.name }
                                val message = restoreMessage(restored.report, ::tr, needLut)
                                // Rawr 17U fork: the fork's own preferences came back too (ForkBackup): the app starts
                                // again to read them. With a report to read first, it asks for that instead.
                                val forkRestored = com.rawr.camera.settings.preferences.ForkBackup.restored
                                if (forkRestored && !restored.report.isEmpty) {
                                    Toast.makeText(this, tr("Close and reopen Rawr to load the restored layout"), Toast.LENGTH_LONG).show()
                                }
                                if (restored.report.isEmpty && needLut.isEmpty()) {
                                    Toast.makeText(this, if (forkRestored) message + "\n" + tr("Rawr restarts to load it") else message, Toast.LENGTH_SHORT).show()
                                    com.rawr.camera.settings.preferences.ForkBackup.restartAfterRestore(this)
                                } else {
                                    restoreNotice = message.substringBefore('\n') to message.substringAfter('\n')
                                }
                            }.onFailure {
                                Toast.makeText(this, it.message ?: "Unable to restore backup", Toast.LENGTH_LONG).show()
                            }
                        }
                    }, "rawr-backup-restore").start()
                }
            }
        }, "rawr-backup-read").start()
    }

    private fun pickSaveDirectory() {
        saveDirectoryPicker.launch(null)
    }

    private fun pickGpuDriver() {
        gpuDriverPicker.launchPicker(this, arrayOf("application/zip", "application/octet-stream", "*/*"))
    }

    private fun pickLut(targetProfileId: String?) {
        pendingLutTargetProfileId = targetProfileId
        lutPicker.launchPicker(this, arrayOf("application/octet-stream", "text/plain", "*/*"))
    }

    private fun returnToCapture() {
        startActivity(
            Intent(this, MainActivity::class.java).apply {
                addFlags(Intent.FLAG_ACTIVITY_CLEAR_TOP or Intent.FLAG_ACTIVITY_SINGLE_TOP)
            }
        )
        finish()
    }

    companion object {
        const val EXTRA_SECTION = "settings_section"
        const val EXTRA_LENS = "settings_lens"

        fun openIntent(context: Context, section: SettingsSection? = null): Intent =
            Intent(context, SettingsActivity::class.java).apply {
                if (section != null) putExtra(EXTRA_SECTION, section.name)
            }

        /** Opens a lens profile's editor (lens names match the capture screen's lens ids). */
        fun openLensIntent(context: Context, lensName: String): Intent =
            Intent(context, SettingsActivity::class.java).putExtra(EXTRA_LENS, lensName)
    }
}
