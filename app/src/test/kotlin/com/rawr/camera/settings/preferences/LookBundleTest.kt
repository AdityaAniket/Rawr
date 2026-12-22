package com.rawr.camera.settings.preferences

import android.content.Context
import androidx.test.core.app.ApplicationProvider
import com.rawr.camera.settings.model.*
import java.io.File
import kotlin.test.*
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/** A look that uses imported LUTs travels as a zip and finds its LUTs again on the other phone. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34])
class LookBundleTest {
    private val app = ApplicationProvider.getApplicationContext<Context>()
    private val cube = (listOf("LUT_3D_SIZE 2") + List(8) { "0 0 0" }).joinToString("\n")

    private fun lut(id: String): ImportedLutProfile {
        val path = "lut_profiles/files/$id.cube"
        File(app.filesDir, path).apply { parentFile!!.mkdirs() }.writeText(cube)
        return ImportedLutProfile(id, "My LUT", listOf(ImportedLutStage(id, "my.cube", path)))
    }

    private fun roundTrip(look: LookSettings, mine: List<ImportedLutProfile>): LookBundle.Installed {
        val out = File(app.cacheDir, "bundle.zip")
        LookBundle.write(app, "Test", look, LookBundle.lutsUsedBy(look, mine), out)
        assertTrue(LookBundle.isZip(out.readBytes().copyOf(4)))
        return LookBundle.install(app, LookBundle.read(app, out.inputStream()), mine)
    }

    @Test fun aLutAlreadyHereIsReusedAndTheLookFollowsIt() {
        val sent = lut("a-id")
        val look = LookSettings(lookLutId = "a-id")
        // The receiving phone has the same LUT under another id.
        val there = ImportedLutProfile("b-id", "Theirs", sent.stages.map { it.copy(relativePath = sent.stages[0].relativePath) })
        val installed = roundTrip(look, listOf(sent)).let { LookBundle.install(app, LookBundle.read(app, File(app.cacheDir, "bundle.zip").inputStream()), listOf(there)) }
        assertEquals("b-id", installed.look.lookLutId)
        assertTrue(installed.newProfiles.isEmpty())
    }

    @Test fun aLutThatIsNotHereIsInstalledWithANewId() {
        val sent = lut("a-id")
        val installed = roundTrip(LookSettings(lookLutId = "a-id"), listOf(sent)).let {
            LookBundle.install(app, LookBundle.read(app, File(app.cacheDir, "bundle.zip").inputStream()), emptyList())
        }
        assertEquals(1, installed.newProfiles.size)
        assertEquals(installed.newProfiles[0].id, installed.look.lookLutId)
        assertTrue(File(app.filesDir, installed.newProfiles[0].stages[0].relativePath).isFile)
    }

    @Test fun aLookWithoutLutsNeedsNoBundle() {
        assertTrue(LookBundle.lutsUsedBy(LookSettings(), emptyList()).isEmpty())
        assertEquals(listOf("gone"), LookBundle.missingLuts(LookSettings(lookLutId = "gone"), emptyList()))
    }
}
