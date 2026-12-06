package com.ecupro.nativeapp

import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Path
import android.view.View
import java.util.Locale

internal class RemapCurveView(context: Context) : View(context) {
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val density = resources.displayMetrics.density
    private var rpm: List<Int> = emptyList()
    private var reference: List<Double> = emptyList()
    private var values: List<Double> = emptyList()
    private var selected = 0

    fun update(axis: List<Int>, original: List<Double>, edited: List<Double>, column: Int) {
        rpm = axis
        reference = original
        values = edited
        selected = column
        invalidate()
    }

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        if (rpm.isEmpty()) return
        val left = 56 * density
        val right = width - 20 * density
        val top = 16 * density
        val bottom = height - 31 * density
        if (right <= left || bottom <= top) return
        val min = minOf(reference.minOrNull() ?: 0.0, values.minOrNull() ?: 0.0)
        val max = maxOf(reference.maxOrNull() ?: 0.0, values.maxOrNull() ?: 0.0)
        val margin = maxOf((max - min) * .13, .1)
        val low = min - margin
        val high = max + margin

        val minRpm = rpm.min()
        val maxRpm = rpm.max()
        val rpmSpan = (maxRpm - minRpm).coerceAtLeast(1)
        fun x(index: Int) = left + (right - left) * (rpm[index] - minRpm) / rpmSpan
        fun y(value: Double) = bottom - (bottom - top) * ((value - low) / (high - low)).toFloat()

        paint.textSize = 10 * density
        paint.style = Paint.Style.FILL
        paint.strokeWidth = density
        paint.textAlign = Paint.Align.RIGHT
        for (step in 0..4) {
            val value = low + (high - low) * step / 4
            paint.color = 0xffdce4f3.toInt()
            canvas.drawLine(left, y(value), right, y(value), paint)
            paint.color = 0xff4c5a78.toInt()
            canvas.drawText(String.format(Locale.getDefault(), "%.2f", value), left - 6 * density,
                y(value) + 3 * density, paint)
        }

        val xLabels = setOf(minRpm, minRpm + rpmSpan / 2, maxRpm)
        paint.textAlign = Paint.Align.CENTER
        for (speed in xLabels) {
            val position = left + (right - left) * (speed - minRpm) / rpmSpan
            canvas.drawText(speed.toString(), position, bottom + 15 * density, paint)
        }

        fun line(points: List<Double>, color: Int, stroke: Float) {
            val path = Path()
            for (index in points.indices) {
                if (index == 0) path.moveTo(x(index), y(points[index]))
                else path.lineTo(x(index), y(points[index]))
            }
            paint.style = Paint.Style.STROKE
            paint.color = color
            paint.strokeWidth = stroke * density
            canvas.drawPath(path, paint)
        }
        line(reference, 0xff8592a9.toInt(), 3f)
        line(values, 0xff473bad.toInt(), 1.7f)
        paint.style = Paint.Style.FILL
        canvas.drawCircle(x(selected), y(values[selected]), 4 * density, paint)
    }
}
