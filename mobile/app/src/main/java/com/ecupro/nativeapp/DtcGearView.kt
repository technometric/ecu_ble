package com.ecupro.nativeapp

import android.animation.ValueAnimator
import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Path
import android.view.View
import android.view.animation.LinearInterpolator
import kotlin.math.cos
import kotlin.math.sin

class DtcGearView(context: Context, private val accent: Int, private val rotating: Boolean) : View(context) {
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val gear = Path()
    private var angle = 0f
    private var animator: ValueAnimator? = null

    init {
        importantForAccessibility = IMPORTANT_FOR_ACCESSIBILITY_NO
    }

    override fun onAttachedToWindow() {
        super.onAttachedToWindow()
        if (!rotating) return
        animator = ValueAnimator.ofFloat(0f, 360f).apply {
            duration = 1050
            repeatCount = ValueAnimator.INFINITE
            interpolator = LinearInterpolator()
            addUpdateListener {
                angle = it.animatedValue as Float
                invalidate()
            }
            start()
        }
    }

    override fun onDetachedFromWindow() {
        animator?.cancel()
        animator = null
        super.onDetachedFromWindow()
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        val radius = minOf(w, h) * .35f
        val teeth = 10
        gear.reset()
        gear.fillType = Path.FillType.EVEN_ODD
        for (point in 0 until teeth * 4) {
            val outer = point % 4 in 1..2
            val direction = point * 2.0 * Math.PI / (teeth * 4)
            val length = if (outer) radius else radius * .77f
            val x = cos(direction).toFloat() * length
            val y = sin(direction).toFloat() * length
            if (point == 0) gear.moveTo(x, y) else gear.lineTo(x, y)
        }
        gear.close()
        gear.addCircle(0f, 0f, radius * .36f, Path.Direction.CW)
    }

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        val limit = minOf(width, height) * .46f
        val checkpoint = canvas.save()
        canvas.translate(width / 2f, height / 2f)
        paint.color = accent
        paint.alpha = 30
        canvas.drawCircle(0f, 0f, limit, paint)
        paint.alpha = 220
        canvas.rotate(angle)
        canvas.drawPath(gear, paint)
        canvas.restoreToCount(checkpoint)
    }
}
