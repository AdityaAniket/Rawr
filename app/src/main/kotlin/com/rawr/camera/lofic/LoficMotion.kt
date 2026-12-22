package com.rawr.camera.lofic

import android.content.Context
import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import kotlin.math.sqrt

/**
 * Record motion over each LOFIC frame's actual exposure for frame selection.
 * Pitch and yaw move the whole image. Roll moves the corners by about 0.6 times as much on this lens.
 */
internal object LoficMotion : SensorEventListener {
    private const val ROLL_SHARE = 0.6f
    private const val SIZE = 512

    private val stampNs = LongArray(SIZE)
    private val rate = Array(3) { FloatArray(SIZE) }
    private var head = 0
    private var count = 0
    private var manager: SensorManager? = null
    private var listening = false

    /** Called about once a second while the camera screen is resumed. */
    @Synchronized
    fun setActive(context: Context, on: Boolean) {
        if (on == listening) return
        if (on) {
            val m = context.applicationContext.getSystemService(SensorManager::class.java) ?: return
            val gyro = m.getDefaultSensor(Sensor.TYPE_GYROSCOPE) ?: return
            count = 0
            head = 0
            manager = m
            listening = m.registerListener(this, gyro, 5_000)
        } else {
            manager?.unregisterListener(this)
            manager = null
            listening = false
            count = 0
        }
    }

    /**
     * How far the phone turned between two moments (rad): the extent of the path the integrated turn rate drew, the
     * blur that turn leaves in a frame exposed over that time. The moments are on the sensor clock, the camera
     * frames' own (as the video stabiliser relies on). Null when the gyroscope does not cover the whole span.
     */
    @Synchronized
    fun swing(fromNs: Long, toNs: Long): Double? {
        if (!listening) return null
        return swingOver(stampNs, rate, head, count, fromNs, toNs)
    }

    internal fun swingOver(
        stamps: LongArray,
        rates: Array<FloatArray>,
        head: Int,
        count: Int,
        fromNs: Long,
        toNs: Long
    ): Double? {
        val size = stamps.size
        if (count < 3 || toNs <= fromNs || size == 0) return null
        val edge = 12_000_000L
        val oldest = stamps[(head + size - count) % size]
        val newest = stamps[(head + size - 1) % size]
        if (oldest > fromNs + edge || newest < toNs - edge) return null
        val angle = DoubleArray(3)
        val low = DoubleArray(3)
        val high = DoubleArray(3)
        var previous = 0L
        var used = 0
        val midNs = fromNs + (toNs - fromNs) / 2L
        var nearestIdx = -1
        var nearestDist = Long.MAX_VALUE
        for (i in count downTo 1) {  // oldest first
            val at = (head + size - i) % size
            val stamp = stamps[at]
            val dist = kotlin.math.abs(stamp - midNs)
            if (dist < nearestDist) {
                nearestDist = dist
                nearestIdx = at
            }
            if (stamp < fromNs) continue
            if (stamp > toNs) break
            if (previous != 0L) {
                val dt = (stamp - previous) * 1e-9
                for (c in 0..2) {
                    angle[c] += rates[c][at] * dt
                    if (angle[c] < low[c]) low[c] = angle[c]
                    if (angle[c] > high[c]) high[c] = angle[c]
                }
            }
            previous = stamp
            used++
        }
        if (used < 2) {
            // Short exposures (<5 ms at 200 Hz gyro) contain 0 or 1 interior sample: estimate angular travel
            // from the nearest covering sample rather than failing swing measurement.
            if (nearestIdx < 0 || nearestDist > edge) return null
            val dt = (toNs - fromNs) * 1e-9
            val rx = rates[0][nearestIdx].toDouble()
            val ry = rates[1][nearestIdx].toDouble()
            val rz = rates[2][nearestIdx].toDouble()
            return sqrt(rx * rx + ry * ry + rz * rz) * dt
        }
        var extent2 = 0.0
        for (c in 0..2) extent2 += (high[c] - low[c]) * (high[c] - low[c])
        return sqrt(extent2)
    }

    @Synchronized
    override fun onSensorChanged(event: SensorEvent) {
        if (event.sensor.type != Sensor.TYPE_GYROSCOPE) return
        stampNs[head] = event.timestamp
        rate[0][head] = event.values[0]
        rate[1][head] = event.values[1]
        rate[2][head] = event.values[2] * ROLL_SHARE
        head = (head + 1) % SIZE
        if (count < SIZE) count++
    }

    override fun onAccuracyChanged(sensor: Sensor?, accuracy: Int) = Unit
}
