package com.nycdesk.app.view

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.view.MotionEvent
import android.view.View
import com.nycdesk.app.input.InputMapper

/**
 * 主控端输入采集板（界面阶段）。
 *
 * 职责边界：只把触摸坐标按协议口径归一化（0..10000）并回调给上层展示，
 * 不构造协议消息、不发包、不做注入——真实 Input 消息接线属于后续内容阶段。
 * 坐标归一化复用纯 Kotlin 的 [InputMapper]，保证与桌面端/服务端同一口径。
 */
class InputPadView(context: Context) : View(context) {
    /** 抬起（ReleaseAll）时回调，用于上层显示"已释放"。 */
    var onPoint: ((x: Int, y: Int) -> Unit)? = null
    var onRelease: (() -> Unit)? = null

    private val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.parseColor("#2F81F7")
        style = Paint.Style.FILL
    }
    private val grid = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.parseColor("#30363D")
        style = Paint.Style.STROKE
        strokeWidth = 1f
    }
    private var lastX = -1f
    private var lastY = -1f

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        val w = width.toFloat()
        val h = height.toFloat()
        if (w <= 0 || h <= 0) return
        // 十字辅助线，示意归一化坐标空间
        canvas.drawLine(w / 2, 0f, w / 2, h, grid)
        canvas.drawLine(0f, h / 2, w, h / 2, grid)
        if (lastX >= 0f) {
            canvas.drawCircle(lastX, lastY, 12f, paint)
        }
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_MOVE -> {
                lastX = event.x.coerceIn(0f, width.toFloat())
                lastY = event.y.coerceIn(0f, height.toFloat())
                val px = if (width > 0) (lastX / width.toFloat()).toDouble() else 0.0
                val py = if (height > 0) (lastY / height.toFloat()).toDouble() else 0.0
                val point = InputMapper.normalizePair(px, py)
                onPoint?.invoke(point.x, point.y)
                invalidate()
                return true
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                lastX = -1f
                lastY = -1f
                onRelease?.invoke()
                invalidate()
                return true
            }
        }
        return super.onTouchEvent(event)
    }
}
