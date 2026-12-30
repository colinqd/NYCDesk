package com.nycdesk.app.view

import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.RectF
import android.os.SystemClock
import android.util.Log
import android.view.MotionEvent
import android.view.View
import com.nycdesk.app.input.TouchGestureTracker
import com.nycdesk.app.input.WheelBarController
import com.nycdesk.app.input.WheelFeel

/**
 * 贴右缘中段的半透明滚轮条（用户 2026-12-30 拍板：双指只做缩放 + 平移，滚轮靠可拖动滚轮条）。
 *
 * 只在自己的矩形内吃触摸（View 本身就是那条矩形，不是全屏遮罩）：画面其他区域的触摸、
 * 手势照常落到下面的 [InputPadView]；条上也不触发 onTrack/onTap/按键/键盘弹出。
 *
 * 手势判定全部在纯 Kotlin 的 [WheelBarController]（40dp/格 + 速度自适应 + 惯性 + 轻点
 * 上半/下半 ±1 格），本类只做三件事：把 MotionEvent 喂给它、按帧驱动惯性、画半透明外观。
 * 发送回调 [onWheel] 由宿主接到现有 `wheelHandler(horizontal = false)`，协议字段与日志口径不变。
 */
class WheelBarView(context: Context) : View(context) {
    private val density = resources.displayMetrics.density

    private val controller = WheelBarController(
        barHeightPx = 0f,
        wheelStepPx = WheelFeel.SLOW_STEP_DP * density,
        wheelUnit = WheelFeel.WHEEL_UNIT,
        tapSlopPx = TouchGestureTracker.DEFAULT_TAP_SLOP_DP * density,
    )

    /** 滚轮输出（delta 为 120 的整数倍，正 = 向上滚）；宿主接到现有 wheelHandler。 */
    var onWheel: ((delta: Int) -> Unit)? = null

    /** 滚轮灵敏度（0.5–3.0），由宿主在初始化与滑杆变化时同步。 */
    var wheelSensitivity: Float
        get() = controller.wheelSensitivity
        set(value) {
            controller.wheelSensitivity = value
        }

    private var inertiaScheduled = false
    private var lastLoggedRect: String? = null

    private val fillPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = UiPalette.SURFACE_ARGB
    }
    private val strokePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = UiPalette.STROKE_ARGB
        style = Paint.Style.STROKE
        strokeWidth = dp(UiPalette.STROKE_DP.toFloat())
    }
    private val inkPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = UiPalette.INK_ARGB
        style = Paint.Style.STROKE
        strokeWidth = dp(2f)
        strokeCap = Paint.Cap.ROUND
    }

    private val inertiaTicker = object : Runnable {
        override fun run() {
            inertiaScheduled = false
            if (controller.advanceInertia(SystemClock.uptimeMillis())) {
                scheduleInertia()
            }
        }
    }

    init {
        alpha = WheelBarLayout.ALPHA
        isClickable = true
        isFocusable = true
        contentDescription = "滚轮条：上下拖动滚动页面，点上半上滚一格、点下半下滚一格"
        controller.onWheel = { delta -> onWheel?.invoke(delta) }
    }

    override fun onLayout(changed: Boolean, left: Int, top: Int, right: Int, bottom: Int) {
        super.onLayout(changed, left, top, right, bottom)
        controller.barHeightPx = height.toFloat()
        val loc = IntArray(2)
        getLocationOnScreen(loc)
        val rect = "${loc[0]},${loc[1]},${loc[0] + width},${loc[1] + height}"
        if (rect != lastLoggedRect) {
            lastLoggedRect = rect
            Log.i("NYCDESK", "wheelbar_rect=$rect visible=${visibility == View.VISIBLE}")
        }
    }

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        val w = width.toFloat()
        val h = height.toFloat()
        if (w <= 0f || h <= 0f) return
        val inset = strokePaint.strokeWidth / 2f
        val radius = w / 2f
        val body = RectF(inset, inset, w - inset, h - inset)
        canvas.drawRoundRect(body, radius, radius, fillPaint)
        canvas.drawRoundRect(body, radius, radius, strokePaint)
        // 上/下箭头 + 中部握把：告诉用户上半上滚、下半下滚、整条可拖。
        val cx = w / 2f
        val arrow = w * 0.18f
        val topY = h * 0.12f
        val bottomY = h * 0.88f
        canvas.drawLine(cx - arrow, topY + arrow, cx, topY, inkPaint)
        canvas.drawLine(cx, topY, cx + arrow, topY + arrow, inkPaint)
        canvas.drawLine(cx - arrow, bottomY - arrow, cx, bottomY, inkPaint)
        canvas.drawLine(cx, bottomY, cx + arrow, bottomY - arrow, inkPaint)
        val gripHalf = w * 0.14f
        val gripStep = h * 0.035f
        for (i in -1..1) {
            val y = h / 2f + i * gripStep
            canvas.drawLine(cx - gripHalf, y, cx + gripHalf, y, inkPaint)
        }
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                parent?.requestDisallowInterceptTouchEvent(true)
                cancelInertia()
                controller.down(event.x, event.y, event.eventTime)
                return true
            }
            MotionEvent.ACTION_MOVE -> {
                controller.move(event.x, event.y, event.eventTime)
                return true
            }
            MotionEvent.ACTION_UP -> {
                controller.up(event.x, event.y, event.eventTime)
                if (controller.isInertiaActive) scheduleInertia()
                performClick()
                return true
            }
            MotionEvent.ACTION_CANCEL -> {
                controller.cancel()
                cancelInertia()
                return true
            }
            // 条上多指：只认第一根手指的拖动/轻点，其余指针事件吃掉即可（不落到输入面）。
            MotionEvent.ACTION_POINTER_DOWN, MotionEvent.ACTION_POINTER_UP -> return true
        }
        return super.onTouchEvent(event)
    }

    override fun performClick(): Boolean {
        super.performClick()
        return true
    }

    /** 停掉惯性（再次触摸、隐藏、控件离窗时）：不让内容在手指离开后继续走。 */
    fun stopInertia() {
        cancelInertia()
    }

    private fun scheduleInertia() {
        if (inertiaScheduled) return
        inertiaScheduled = true
        postOnAnimation(inertiaTicker)
    }

    private fun cancelInertia() {
        inertiaScheduled = false
        removeCallbacks(inertiaTicker)
        controller.stopInertia()
    }

    override fun onDetachedFromWindow() {
        cancelInertia()
        super.onDetachedFromWindow()
    }

    private fun dp(value: Float): Float = value * density
}
