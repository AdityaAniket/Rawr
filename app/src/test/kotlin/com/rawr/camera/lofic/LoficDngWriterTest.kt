package com.rawr.camera.lofic

import com.rawr.camera.renderer.FloatDngInfo
import java.io.ByteArrayOutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder
import kotlin.test.*
import org.junit.Rule
import org.junit.rules.TemporaryFolder
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34])
class LoficDngWriterTest {
    @get:Rule val files = TemporaryFolder()
    private fun writer(ev: Double, floating: Boolean = true) = LoficDngWriter(
        4, 2, "Xiaomi", "17", "17 / LOFIC 1x", "Rawr", 6, 20_000_000L, 797, ev,
        null, null, null, null, null, null, null, null, null,
        noiseProfile = doubleArrayOf(5.6e-7, 1.5e-12), floatSamples = floating
    )

    @Test fun dimMergeChangesOnlyHeaderAndPreservesSignalAndNoise() {
        for ((peak, expected) in listOf(4054f to 8007, 10768f to 16006, 20000f to 32004, 32004f to 64000, 64000f to 64000)) {
            val dng = writer(9.630981)
            val row = { y: Int, v: FloatArray ->
                floatArrayOf(6f, 8f, 10.23f, if (y == 1) peak else 9f).forEachIndexed { x, sample ->
                    v[x] = (sample - 8f) / 63992f
                }
            }
            val reference = ByteArrayOutputStream()
            assertEquals(64000, dng.write(reference, row))
            val file = files.newFile()
            assertEquals(expected, file.outputStream().use { dng.write(it, row) })
            val bytes = file.readBytes()
            val data = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
            val entry = (0 until data.getShort(8).toInt()).map { 10 + 12 * it }.single { data.getShort(it).toInt() and 65535 == 50717 }
            assertEquals(expected, data.getInt(entry + 8))
            assertEquals(reference.size(), bytes.size)
            assertEquals(reference.toByteArray().takeLast(16), bytes.takeLast(16))
            val info = assertNotNull(FloatDngInfo.read(file))
            val k = 63992.0 / (expected - 8)
            assertEquals(9.630981 - kotlin.math.log2(k), info.baselineExposure!!, 1e-6)
            assertEquals(5.6e-7 * k, info.noiseSlope!!)
            assertEquals(1.5e-12 * k * k, info.noiseOffset!!)
        }
    }

    @Test fun normalExposureAndIntegerOutputKeepOriginalEncoding() {
        for ((ev, floating) in listOf(4.658327 to true, 9.630981 to false)) {
            val dng = writer(ev, floating)
            val file = files.newFile()
            val stream = ByteArrayOutputStream()
            dng.write(stream) { _, v -> v.fill(0.0001f) }
            file.outputStream().use { out -> dng.write(out) { _, v -> v.fill(0.0001f) } }
            assertContentEquals(stream.toByteArray(), file.readBytes())
        }
    }
}
