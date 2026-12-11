package com.ecupro.diag

import android.animation.ValueAnimator
import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.RectF
import android.os.Build
import android.os.SystemClock
import android.util.AttributeSet
import android.view.View
import kotlin.math.min

/** Decorative radar. It does not start, stop or interact with Bluetooth scanning. */
class ScannerRadarView @JvmOverloads constructor(context: Context, attrs: AttributeSet? = null, defStyleAttr: Int = 0) : View(context, attrs, defStyleAttr) {
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val bounds = RectF()
    private val brand = requireNotNull(context.getDrawable(R.drawable.ic_ecupro_brand)).mutate().apply { setBounds(-30, -30, 30, 30) }
    private var searching = false
    private var epoch = 0L

    fun setSearching(value: Boolean) {
        if (searching == value) return
        searching = value
        epoch = SystemClock.uptimeMillis()
        invalidate()
    }

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        val side = min(width, height).toFloat()
        if (side <= 0f) return
        val animate = searching && isShown && windowVisibility == VISIBLE &&
            (Build.VERSION.SDK_INT < 26 || ValueAnimator.areAnimatorsEnabled())
        val phase = if (animate) ((SystemClock.uptimeMillis() - epoch) % 2400L) / 2400f else 0.12f
        canvas.save()
        canvas.translate(width / 2f, height / 2f)
        canvas.scale(side / 160f, side / 160f)
        // Work in a normalized 160 x 160 canvas; no per-frame allocations.
        paint.style = Paint.Style.STROKE
        paint.strokeWidth = 1.4f
        paint.color = Color.rgb(187, 182, 227)
        for (r in 1..3) canvas.drawCircle(0f, 0f, r * 24f, paint)
        paint.color = Color.argb((110 * (1f - phase)).toInt(), 81, 70, 155)
        paint.strokeWidth = 3f
        canvas.drawCircle(0f, 0f, 34f + 39f * phase, paint)
        bounds.set(-71f, -71f, 71f, 71f)
        paint.color = Color.rgb(81, 70, 155)
        paint.strokeWidth = 3.5f
        paint.strokeCap = Paint.Cap.ROUND
        canvas.drawArc(bounds, phase * 360f - 90f, 76f, false, paint)
        // Use the original splash logo, without an added panel or center disc.
        brand.draw(canvas)
        canvas.restore()
        // Only schedule a new frame while visible; no independent timer or BLE action.
        if (animate) postInvalidateOnAnimation()
    }
}
