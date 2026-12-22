package com.rawr.camera.renderer

import java.io.File
import java.io.RandomAccessFile
import java.nio.ByteBuffer
import java.nio.ByteOrder
import kotlin.math.*

/**
 * Rawr 17U fork: whether a DNG's first IFD holds float CFA samples (SampleFormat 3,
 * as the LOFIC DNGs were written up to 02/12), whether it is a Rawr LOFIC merge
 * (UniqueCameraModel ".../ LOFIC ...", float or 16-bit integer) and its
 * BaselineExposure. Read from the TIFF header only; null when the file is not a
 * readable TIFF.
 */
internal data class FloatDngInfo(val floatSamples: Boolean, val baselineExposure: Double?, val lofic: Boolean = false,
                                 val noiseSlope: Double? = null, val noiseOffset: Double? = null) {
    /** A LOFIC merge in either encoding, or any float DNG: the renderer's float-DNG treatment. */
    val loficLike: Boolean get() = floatSamples || lofic

    /** Neutral green, relative to 18% gray. NoiseProfile uses units normalized to the merged white level. */
    fun agxRange(): LoficAgxRange? {
        if (!lofic) return null
        val baseline = baselineExposure?.takeIf { it.isFinite() } ?: return null
        val s = noiseSlope?.takeIf { it >= 0.0 } ?: return null
        val o = noiseOffset?.takeIf { it >= 0.0 } ?: return null
        // SNR = 1 when x² = Sx + O. Ignore unusable profiles rather than replacing the user's curve.
        val noiseFloor = (s + sqrt(s * s + 4 * o)) / 2
        if (!(noiseFloor > 0 && noiseFloor < 1)) return null
        // RendererJni LOFIC metered anchor. Manual exposure adjustments remain relative to this range.
        // The Long/Short ratio can add nearly 8 EV to the viewfinder's 6 EV of gain.
        // The renderer carries the part above 64x as exposure, including it in the noise floor.
        val white = (baseline.coerceIn(-8.0, 14.0) + 1.1).coerceAtLeast(-3.0) - log2(0.18)
        val black = white + log2(noiseFloor)
        if (black >= 0 || white <= 0) return null
        return LoficAgxRange((ceil(white * 10) / 10).toFloat().coerceIn(1f, 12f),
            (floor(black * 10) / 10).toFloat().coerceIn(-20f, -1f))
    }

    companion object {
        private const val SAMPLE_FORMAT = 339
        private const val BASELINE_EXPOSURE = 50730
        private const val UNIQUE_CAMERA_MODEL = 50708
        private const val NOISE_PROFILE = 51041

        fun read(file: File): FloatDngInfo? = try {
            RandomAccessFile(file, "r").use { raf ->
                val header = ByteArray(8)
                raf.readFully(header)
                val order = when {
                    header[0] == 'I'.code.toByte() && header[1] == 'I'.code.toByte() -> ByteOrder.LITTLE_ENDIAN
                    header[0] == 'M'.code.toByte() && header[1] == 'M'.code.toByte() -> ByteOrder.BIG_ENDIAN
                    else -> return null
                }
                val head = ByteBuffer.wrap(header).order(order)
                if (head.getShort(2).toInt() != 42) return null
                val ifd = head.getInt(4).toLong() and 0xffffffffL
                if (ifd < 8 || ifd + 2 > raf.length()) return null
                raf.seek(ifd)
                val countBytes = ByteArray(2)
                raf.readFully(countBytes)
                val count = ByteBuffer.wrap(countBytes).order(order).short.toInt() and 0xffff
                if (count == 0 || ifd + 2 + count * 12L > raf.length()) return null
                val entries = ByteArray(count * 12)
                raf.readFully(entries)
                val e = ByteBuffer.wrap(entries).order(order)
                var floatSamples = false
                var baseline: Double? = null
                var lofic = false
                var slope: Double? = null
                var noise: Double? = null
                for (i in 0 until count) {
                    val at = i * 12
                    val tag = e.getShort(at).toInt() and 0xffff
                    val type = e.getShort(at + 2).toInt() and 0xffff
                    if (tag == SAMPLE_FORMAT && type == 3) {
                        floatSamples = (e.getShort(at + 8).toInt() and 0xffff) == 3
                    } else if (tag == UNIQUE_CAMERA_MODEL && type == 2) {
                        val n = e.getInt(at + 4)
                        if (n in 1..256) {
                            val text = ByteArray(n)
                            if (n <= 4) for (j in 0 until n) text[j] = e.get(at + 8 + j)
                            else {
                                val offset = e.getInt(at + 8).toLong() and 0xffffffffL
                                if (offset + n <= raf.length()) {
                                    raf.seek(offset)
                                    raf.readFully(text)
                                }
                            }
                            lofic = String(text, Charsets.US_ASCII).contains("/ LOFIC ")
                        }
                    } else if (tag == NOISE_PROFILE && type == 12 && e.getInt(at + 4) == 6) {
                        val offset = e.getInt(at + 8).toLong() and 0xffffffffL
                        if (offset + 48 <= raf.length()) {
                            raf.seek(offset + 16) // Second pair of TIFF DOUBLEs is green.
                            val pair = ByteBuffer.wrap(ByteArray(16).also { raf.readFully(it) }).order(order)
                            slope = pair.double
                            noise = pair.double
                        }
                    } else if (tag == BASELINE_EXPOSURE && type == 10 && e.getInt(at + 4) == 1) {
                        val offset = e.getInt(at + 8).toLong() and 0xffffffffL
                        if (offset + 8 <= raf.length()) {
                            val value = ByteArray(8)
                            raf.seek(offset)
                            raf.readFully(value)
                            val v = ByteBuffer.wrap(value).order(order)
                            val den = v.getInt(4)
                            if (den != 0) baseline = v.getInt(0).toDouble() / den
                        }
                    }
                }
                FloatDngInfo(floatSamples, baseline?.takeIf { it.isFinite() }, lofic, slope, noise)
            }
        } catch (ignored: java.io.IOException) {
            null
        }
    }
}
