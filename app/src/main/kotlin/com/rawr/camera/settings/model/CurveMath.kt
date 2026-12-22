package com.rawr.camera.settings.model

import kotlin.math.abs
import kotlin.math.sqrt

/**
 * A grading curve as the render evaluates it: darktable's monotone Hermite spline (curve_tools.c monotone_hermite_set,
 * Fritsch and Carlson's limiter) through the points, and past the outer points a straight line with the end tangent.
 * The editor draws this, so what is on screen is the curve that renders.
 */
class CurveSpline(points: List<CurvePoint>) {
    private val xs = DoubleArray(points.size) { points[it].x.toDouble() }
    private val ys = DoubleArray(points.size) { points[it].y.toDouble() }
    private val m = DoubleArray(points.size + 1)
    private val n = points.size

    init {
        if (n >= 2) {
            val delta = DoubleArray(n)
            for (i in 0 until n - 1) delta[i] = (ys[i + 1] - ys[i]) / (xs[i + 1] - xs[i])
            delta[n - 1] = delta[n - 2]
            m[0] = delta[0]
            m[n - 1] = delta[n - 1]
            for (i in 1 until n - 1) m[i] = (delta[i - 1] + delta[i]) * 0.5
            for (i in 0 until n) {
                if (abs(delta[i]) < 2 * 1.1754943508222875e-38) {
                    m[i] = 0.0; m[i + 1] = 0.0
                } else {
                    val alpha = m[i] / delta[i]; val beta = m[i + 1] / delta[i]; val tau = alpha * alpha + beta * beta
                    if (tau > 9) {
                        m[i] = 3 * alpha * delta[i] / sqrt(tau)
                        m[i + 1] = 3 * beta * delta[i] / sqrt(tau)
                    }
                }
            }
        }
    }

    fun eval(v: Float): Float {
        if (n < 2) return v
        val x = v.toDouble()
        if (x <= xs[0]) return (ys[0] + m[0] * (x - xs[0])).toFloat()
        if (x >= xs[n - 1]) return (ys[n - 1] + m[n - 1] * (x - xs[n - 1])).toFloat()
        var i = n - 2
        for (k in 0 until n - 2) if (x < xs[k + 1]) { i = k; break }
        val h = xs[i + 1] - xs[i]; val t = (x - xs[i]) / h; val t2 = t * t; val t3 = t2 * t
        return ((2 * t3 - 3 * t2 + 1) * ys[i] + (t3 - 2 * t2 + t) * h * m[i] +
            (-2 * t3 + 3 * t2) * ys[i + 1] + (t3 - t2) * h * m[i + 1]).toFloat()
    }
}
