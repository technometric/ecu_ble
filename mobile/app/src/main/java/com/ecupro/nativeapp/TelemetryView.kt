package com.ecupro.nativeapp

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import android.view.View

/** RPM display for the diagnostic dashboard and its rolling chart. */
class TelemetryView(context: Context, private val accent: Int) : View(context) {
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val density = resources.displayMetrics.density
    private var chart = false
    private var rpm: Float? = null
    private var samples = emptyList<Float?>()
    private val rpmLimit = 14000f

    fun update(showChart: Boolean, currentRpm: Float?, history: List<Float?>) {
        chart = showChart
        rpm = currentRpm
        samples = history
        invalidate()
    }

    override fun onDraw(canvas: Canvas) {
        val w = width.toFloat()
        val h = height.toFloat()
        if (w <= 0 || h <= 0) return
        if (chart) drawChart(canvas, w, h) else drawGauge(canvas, w, h)
    }

    private fun drawGauge(canvas: Canvas, w: Float, h: Float) {
        val radius = minOf(w * .42f, h * .43f)
        val centerY = h * .5f
        val arc = RectF(w / 2 - radius, centerY - radius, w / 2 + radius, centerY + radius)
        paint.style = Paint.Style.STROKE
        paint.strokeCap = Paint.Cap.ROUND
        paint.strokeWidth = 12 * density
        paint.color = Color.rgb(225, 231, 237)
        canvas.drawArc(arc, 150f, 240f, false, paint)
        val rpm = this.rpm
        if (rpm != null) {
            paint.color = accent
            canvas.drawArc(arc, 150f, 240f * (rpm / rpmLimit).coerceIn(0f, 1f), false, paint)
        }
        paint.style = Paint.Style.FILL
        paint.textAlign = Paint.Align.CENTER
        paint.color = Color.rgb(32, 38, 49)
        paint.textSize = 30 * density
        canvas.drawText(rpm?.toInt()?.toString() ?: "—", w / 2, centerY, paint)
        paint.textSize = 13 * density
        canvas.drawText("rpm", w / 2, centerY + 22 * density, paint)
    }

    private fun drawChart(canvas: Canvas, w: Float, h: Float) {
        val left = 42 * density
        val right = w - 8 * density
        val top = 16 * density
        val bottom = h - 20 * density
        if (left >= right || top >= bottom) return
        paint.textAlign = Paint.Align.RIGHT
        paint.textSize = 11 * density
        paint.strokeWidth = density
        for (i in 0..4) {
            val y = bottom - (bottom - top) * i / 4
            paint.color = Color.rgb(225, 231, 237)
            canvas.drawLine(left, y, right, y, paint)
            paint.color = Color.DKGRAY
            canvas.drawText((rpmLimit * i / 4).toInt().toString(), left - 5 * density, y + 4 * density, paint)
        }
        val line = Path()
        var continuous = false
        for ((index, rpm) in samples.withIndex()) {
            if (rpm == null) {
                continuous = false
                continue
            }
            val x = right - (right - left) * (samples.lastIndex - index) / 119
            val y = bottom - (bottom - top) * (rpm / rpmLimit).coerceIn(0f, 1f)
            if (continuous) line.lineTo(x, y) else line.moveTo(x, y)
            continuous = true
        }
        paint.color = accent
        paint.style = Paint.Style.STROKE
        paint.strokeWidth = 2 * density
        canvas.drawPath(line, paint)
        paint.style = Paint.Style.FILL
    }
}
