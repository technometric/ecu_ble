package com.ecupro.nativeapp

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import android.graphics.RadialGradient
import android.graphics.Shader
import android.graphics.SweepGradient
import android.graphics.Matrix
import android.graphics.Typeface
import android.view.View

/** RPM display for the diagnostic dashboard and its rolling chart. */
class TelemetryView(context: Context, private val accent: Int) : View(context) {
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val density = resources.displayMetrics.density
    private var chart = false
    private var rpm: Float? = null
    private var samples = emptyList<Float?>()
    private val rpmLimit = 14000f
    private var face: RadialGradient? = null
    private var arcColors: SweepGradient? = null

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        val radius = minOf(w * .46f, h * .48f)
        if (radius <= 0f) return
        face = RadialGradient(w / 2f, h / 2f, radius,
            intArrayOf(0xff2d3978.toInt(), 0xff122044.toInt()), null, Shader.TileMode.CLAMP)
        arcColors = SweepGradient(w / 2f, h / 2f,
            intArrayOf(0xff62e7e5.toInt(), 0xff8ebeff.toInt(), 0xffe684df.toInt()),
            floatArrayOf(0f, .36f, .69f)).apply {
                setLocalMatrix(Matrix().apply { setRotate(145f, w / 2f, h / 2f) })
            }
    }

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
        val radius = minOf(w * .46f, h * .48f)
        val centerX = w / 2
        val centerY = h / 2
        paint.style = Paint.Style.FILL
        paint.color = 0xff132144.toInt()
        paint.shader = face
        canvas.drawCircle(centerX, centerY, radius, paint)
        paint.shader = null
        paint.style = Paint.Style.STROKE
        paint.strokeWidth = density
        paint.color = 0x55a9bcff
        canvas.drawCircle(centerX, centerY, radius - density, paint)
        val track = radius * .82f
        val arc = RectF(centerX - track, centerY - track, centerX + track, centerY + track)
        paint.style = Paint.Style.STROKE
        paint.strokeCap = Paint.Cap.ROUND
        paint.strokeWidth = 4 * density
        paint.color = 0xff4a5792.toInt()
        canvas.drawArc(arc, 145f, 250f, false, paint)
        val current = rpm
        if (current != null) {
            paint.shader = arcColors
            canvas.drawArc(arc, 145f, 250f * (current / rpmLimit).coerceIn(0f, 1f), false, paint)
            paint.shader = null
        }
        paint.style = Paint.Style.FILL
        paint.textAlign = Paint.Align.CENTER
        paint.textSize = radius * .12f
        for (tick in 0..28) {
            val angle = Math.toRadians(145.0 + 250.0 * tick / 28)
            val dx = kotlin.math.cos(angle).toFloat()
            val dy = kotlin.math.sin(angle).toFloat()
            val major = tick % 4 == 0
            val inner = track * if (major) .88f else .94f
            paint.color = if (major) Color.WHITE else Color.rgb(113, 135, 157)
            paint.strokeWidth = (if (major) 2f else 1f) * density
            canvas.drawLine(centerX + dx * inner, centerY + dy * inner,
                centerX + dx * track, centerY + dy * track, paint)
            if (major) {
                val labelRadius = track * .73f
                canvas.drawText((tick / 2).toString(), centerX + dx * labelRadius,
                    centerY + dy * labelRadius + paint.textSize / 3, paint)
            }
        }
        paint.color = Color.WHITE
        paint.typeface = Typeface.MONOSPACE
        paint.textSize = radius * .34f
        canvas.drawText(current?.toInt()?.toString() ?: "—", centerX, centerY + radius * .13f, paint)
        paint.color = Color.rgb(161, 182, 204)
        paint.textSize = radius * .11f
        canvas.drawText("RPM", centerX, centerY + radius * .31f, paint)
        val peak = samples.filterNotNull().maxOrNull()
        canvas.drawText("PEAK  ${peak?.toInt() ?: "—"}", centerX, centerY + radius * .48f, paint)
        paint.typeface = Typeface.DEFAULT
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
            paint.color = 0x597c90e6
            canvas.drawLine(left, y, right, y, paint)
            paint.color = 0xffd3daff.toInt()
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
