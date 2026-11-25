package com.nycdesk.app.view

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.view.MotionEvent
import android.view.View
import com.nycdesk.app.input.InputMapper
import com.nycdesk.app.input.TouchGestureTracker

/**
 * 主控端输入采集板。
 *
 * 职责边界：只做「触摸手势 → 鼠标语义」与坐标归一化（0..10000），
 * **不**构造协议消息、**不**发包、**不**做注入——发什么、怎么发由 MainActivity 决定。
 *
 * 手势判定本身放在纯 Kotlin 的 [TouchGestureTracker]（无 android.* 依赖，可 JVM 单测），
 * 本类只负责：把 MotionEvent 的多指信息喂给它、把像素坐标归一化、画视觉反馈。
 *
 * 对外回调（上层接线）：
 *   - [onPoint]   —— 光标移动（拖动中/点击落点/双指中心），语义 = MouseMove
 *   - [onButton]  —— 鼠标按键 down/up，button 取协议 MouseButton 口径（"Left"/"Right"）
 *   - [onWheel]   —— 滚轮，delta 为 120 的整数倍，正值 = 向上滚
 *   - [onRelease] —— 手势被取消且当时确实按着键时才触发（语义 = ReleaseAll）；
 *                    **不再**在每次 ACTION_UP 无条件下发，否则会把远端按键状态全部撤销。
 */
class InputPadView(context: Context) : View(context) {
    /** 光标移动：x/y 已归一化到 0..10000。 */
    var onPoint: ((x: Int, y: Int) -> Unit)? = null

    /** 鼠标按键：x/y 已归一化；down=true 按下，false 抬起。 */
    var onButton: ((button: String, x: Int, y: Int, down: Boolean) -> Unit)? = null

    /** 滚轮：delta 为 120 的倍数（正 = 向上滚）；x/y 为滚轮发生时的归一化光标位置。 */
    var onWheel: ((delta: Int, x: Int, y: Int) -> Unit)? = null

    /**
     * 「全释放」回调：仅在手势被系统取消（ACTION_CANCEL）且当时确实按着键时触发。
     *
     * 语义变更说明：改造前每次 ACTION_UP 都会发 ReleaseAll，等于每点一下就撤销远端所有按键状态；
     * 现在按键的按下/抬起由 [onButton] 精确配对，ReleaseAll 只作为异常收尾的兜底。
     */
    var onRelease: (() -> Unit)? = null

    private val density = resources.displayMetrics.density
    private val tracker = TouchGestureTracker(
        tapTimeoutMs = TouchGestureTracker.DEFAULT_TAP_TIMEOUT_MS,
        tapSlopPx = TouchGestureTracker.DEFAULT_TAP_SLOP_DP * density,
        wheelStepPx = TouchGestureTracker.DEFAULT_WHEEL_STEP_DP * density,
        wheelUnit = TouchGestureTracker.DEFAULT_WHEEL_UNIT,
    )

    private val dotPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.parseColor("#2F81F7")
        style = Paint.Style.FILL
    }
    private val ringPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.parseColor("#D29922")
        style = Paint.Style.STROKE
        strokeWidth = dip(2f)
    }
    private val grid = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.parseColor("#30363D")
        style = Paint.Style.STROKE
        strokeWidth = 1f
    }
    private var lastX = -1f
    private var lastY = -1f

    /** 长按定时器是否已排上（避免重复 post）。 */
    private var longPressScheduled = false

    private val longPressRunnable = Runnable {
        longPressScheduled = false
        if (tracker.longPressFired()) {
            // 长按已成立：金色描边提示「右键已按下」，抬手时自动消失。
            invalidate()
        }
    }

    init {
        // 手势判定结果 → 上层回调（坐标在这里统一归一化，判定器只认像素）。
        tracker.onMove = { x, y ->
            val point = normalize(x, y)
            lastX = x
            lastY = y
            if (point != null) onPoint?.invoke(point.first, point.second)
            invalidate()
        }
        tracker.onButton = { button, x, y, down ->
            val point = normalize(x, y)
            if (point != null) onButton?.invoke(button, point.first, point.second, down)
            invalidate()
        }
        tracker.onWheel = { delta, x, y ->
            val point = normalize(x, y)
            if (point != null) onWheel?.invoke(delta, point.first, point.second)
        }
        tracker.onRelease = { onRelease?.invoke() }
    }

    /** 像素坐标 → 协议归一化坐标；View 尺寸未测得时返回 null（不发半个坐标）。 */
    private fun normalize(x: Float, y: Float): Pair<Int, Int>? {
        val w = width
        val h = height
        if (w <= 0 || h <= 0) return null
        val cx = x.coerceIn(0f, w.toFloat())
        val cy = y.coerceIn(0f, h.toFloat())
        val point = InputMapper.normalizePair(cx / w.toFloat().toDouble(), cy / h.toFloat().toDouble())
        return point.x to point.y
    }

    private fun dip(value: Float): Float = value * density

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        val w = width.toFloat()
        val h = height.toFloat()
        if (w <= 0 || h <= 0) return
        // 十字辅助线，示意归一化坐标空间
        canvas.drawLine(w / 2, 0f, w / 2, h, grid)
        canvas.drawLine(0f, h / 2, w, h / 2, grid)
        if (lastX >= 0f) {
            canvas.drawCircle(lastX, lastY, dip(6f), dotPaint)
            if (tracker.isButtonHeld) {
                // 长按右键按住中：外圈描边，提示当前有一个按键处于 down 状态。
                canvas.drawCircle(lastX, lastY, dip(12f), ringPaint)
            }
        }
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                val pointers = event.pointerCount
                tracker.down(event.x, event.y, event.eventTime, pointers)
                if (pointers == 1) scheduleLongPress()
                lastX = event.x.coerceIn(0f, width.toFloat())
                lastY = event.y.coerceIn(0f, height.toFloat())
                invalidate()
                return true
            }
            MotionEvent.ACTION_POINTER_DOWN -> {
                // 第二根手指落下：撤销长按定时器，转双指滚动（判定器内部处理状态迁移）。
                cancelLongPressTimer()
                tracker.down(event.x, event.y, event.eventTime, event.pointerCount)
                invalidate()
                return true
            }
            MotionEvent.ACTION_MOVE -> {
                // 一旦移动，长按就不再成立（判定器自己也会按阈值复核）。
                tracker.move(event.x, event.y, event.pointerCount)
                lastX = event.x.coerceIn(0f, width.toFloat())
                lastY = event.y.coerceIn(0f, height.toFloat())
                invalidate()
                return true
            }
            MotionEvent.ACTION_POINTER_UP -> {
                // 抬起的是副指：剩余手指数交给判定器，≥1 时保持滚动状态不误判成 tap。
                tracker.up(event.x, event.y, event.eventTime, event.pointerCount - 1)
                return true
            }
            MotionEvent.ACTION_UP -> {
                cancelLongPressTimer()
                tracker.up(event.x, event.y, event.eventTime, 0)
                lastX = -1f
                lastY = -1f
                invalidate()
                return true
            }
            MotionEvent.ACTION_CANCEL -> {
                cancelLongPressTimer()
                tracker.cancel()
                lastX = -1f
                lastY = -1f
                invalidate()
                return true
            }
        }
        return super.onTouchEvent(event)
    }

    private fun scheduleLongPress() {
        if (longPressScheduled) return
        longPressScheduled = true
        postDelayed(longPressRunnable, TouchGestureTracker.DEFAULT_TAP_TIMEOUT_MS)
    }

    private fun cancelLongPressTimer() {
        if (!longPressScheduled) return
        longPressScheduled = false
        removeCallbacks(longPressRunnable)
    }

    override fun onDetachedFromWindow() {
        cancelLongPressTimer()
        super.onDetachedFromWindow()
    }
}
