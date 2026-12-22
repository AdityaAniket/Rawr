package com.rawr.camera.settings

import com.rawr.camera.settings.preferences.BackupInfo
import com.rawr.camera.settings.preferences.BackupSection
import com.rawr.camera.settings.preferences.RestoreReport

/** Sections tuned to the phone they were made on: unticked by default when restoring a backup from another phone. */
internal val phoneTunedSections = setOf(BackupSection.Capture, BackupSection.Video, BackupSection.LensProfiles)

/** Whether [section] starts ticked in the restore dialog. */
internal fun restoreDefault(section: BackupSection, info: BackupInfo): Boolean =
    section.defaultOn && (info.sameModel || section !in phoneTunedSections)

/**
 * The lines the restore dialog shows above the sections: where the backup came from, which app made it and
 * when, and what it holds. [tr] translates the fixed words; [formatDate] turns the creation time into text.
 */
internal fun backupSummary(info: BackupInfo, tr: (String) -> String, formatDate: (Long) -> String): List<String> =
    buildList {
        add(tr("Made on") + " " + (info.deviceName ?: tr("Unknown phone")))
        if (info.sameModel && info.deviceName != null) add(tr("Same model as this phone"))
        info.androidVersion?.let { add(tr("Android") + " " + it) }
        info.appVersion?.let { version ->
            add("Rawr $version" + (info.appBuildType?.takeIf { it != "release" }?.let { " ($it)" } ?: ""))
        }
        info.createdAtMs?.let { add(formatDate(it)) }
        info.lensProfileCount?.let { add(tr("Lens profiles") + ": " + it) }
        info.lutProfileCount?.let { add(tr("LUT profiles") + ": " + it) }
        if (!info.sameModel) {
            add(tr("From another phone: Capture, Video encoder and Lens profiles are tuned to the phone they came from, so they start unticked."))
        }
    }

/**
 * The message after a restore. Restoring in add mode says what each library got: "Saved looks: added 2,
 * skipped 1 (you already have it)", so a skipped item is never a surprise.
 */
internal fun restoreMessage(report: RestoreReport, tr: (String) -> String, looksNeedingLut: List<String> = emptyList()): String {
    val lines = BackupSection.entries.filter { it in report.added || it in report.skipped }.map { section ->
        val added = report.added[section] ?: 0
        val skipped = report.skipped[section] ?: 0
        tr(section.label) + ": " + tr("added") + " " + added +
            if (skipped > 0) ", " + tr("skipped") + " " + skipped + " (" + tr("you already have them") + ")" else ""
    }
    val warning = if (looksNeedingLut.isEmpty()) emptyList() else listOf(
        tr("Needs a LUT that is not on this phone") + ": " + looksNeedingLut.joinToString(", ") + ". " +
            tr("Restore the LUT profiles too, or import the look as a .zip that carries them."))
    return (listOf(tr("Backup restored")) + lines + warning).joinToString("\n")
}
