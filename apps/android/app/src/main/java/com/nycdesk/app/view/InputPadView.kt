package com.nycdesk.app.view

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.view.MotionEvent
import android.view.View
import com.nycdesk.app.input.TouchGestureTracker
import kotlin.math.hypot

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
 *   - [onZoom]    —— 双指捏合的本地缩放倍数（不改远端，只改画面摆放与落点映射）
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
     * 本地缩放：factor 为相对上一次的倍数，锚点 (focusX, focusY) 是本 View 像素坐标。
     *
     * 缩放是**本端**行为（只改画面摆放与落点映射），不发任何协议消息——远端分辨率没变。
     */
    var onZoom: ((focusX: Float, focusY: Float, factor: Float) -> Unit)? = null

    /**
     * 画面几何：由 MainActivity 注入，与视频视图共用同一份状态。
     *
     * 采集板必须按同一块内容矩形归一化，否则视频一出现黑边，板上的「画面角落」和
     * 视频里的角落就不是同一个点了——用户按看见的画面点，落点却偏了一段黑边。
     */
    var viewport: RemoteViewport? = null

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
        pinchSlopPx = TouchGestureTracker.DEFAULT_PINCH_SLOP_DP * density,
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
        tracker.onZoom = { x, y, factor ->
            onZoom?.invoke(x, y, factor)
            invalidate()
        }
        tracker.onRelease = { onRelease?.invoke() }
    }

    /**
     * 像素坐标 → 协议归一化坐标；View 尺寸未测得时返回 null（不发半个坐标）。
     *
     * 归一化基准是**画面内容矩形**而不是本控件全幅：黑边存在时两者不同，
     * 按控件全幅算会整体偏一段黑边宽度。黑边内的点由 [LetterboxFit.normalize] 夹到边缘。
     */
    private fun normalize(x: Float, y: Float): Pair<Int, Int>? {
        val w = width
        val h = height
        if (w <= 0 || h <= 0) return null
        val fit = viewport?.fit(w.toDouble(), h.toDouble())
            ?: LetterboxFit.contain(w.toDouble(), h.toDouble(), LetterboxFit.DEFAULT_ASPECT)
        return fit.normalize(x.toDouble(), y.toDouble())
    }

    /** 双指间距（像素）；不足两指时返回 [TouchGestureTracker.NO_SPAN]。 */
    private fun spanOf(event: MotionEvent): Float {
        if (event.pointerCount < 2) return TouchGestureTracker.NO_SPAN
        return hypot(event.getX(0) - event.getX(1), event.getY(0) - event.getY(1))
    }

    private fun centroidX(event: MotionEvent): Float {
        var sum = 0f
        for (i in 0 until event.pointerCount) sum += event.getX(i)
        return sum / event.pointerCount
    }

    private fun centroidY(event: MotionEvent): Float {
        var sum = 0f
        for (i in 0 until event.pointerCount) sum += event.getY(i)
        return sum / event.pointerCount
    }

    private fun dip(value: Float): Float = value * density

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        val w = width.toFloat()
        val h = height.toFloat()
        if (w <= 0 || h <= 0) return
        // 画出画面内容矩形：这块板的可点区域与视频里那幅画面是同一条边界，
        // 用户据此知道自己点在远端画面的哪个位置（黑边区域会夹到边缘）。
        val fit = viewport?.fit(w.toDouble(), h.toDouble())
            ?: LetterboxFit.contain(w.toDouble(), h.toDouble(), LetterboxFit.DEFAULT_ASPECT)
        if (!fit.isEmpty) {
            val left = fit.offsetX.toFloat()
            val top = fit.offsetY.toFloat()
            val right = left + fit.contentWidth.toFloat()
            val bottom = top + fit.contentHeight.toFloat()
            canvas.drawRect(left, top, right, bottom, grid)
            // 十字辅助线，示意归一化坐标空间（内容区中心）
            canvas.drawLine((left + right) / 2, top, (left + right) / 2, bottom, grid)
            canvas.drawLine(left, (top + bottom) / 2, right, (top + bottom) / 2, grid)
        }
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
                // 采集板在 ScrollView 里：不声明「本次手势归我」，竖直方向的拖动会被父容器
                // 当成滚动抢走（手势收到 ACTION_CANCEL，光标只挪一下就断，页面反而滚了）。
                // 点在采集板上就一定是「操作远端」，父容器从头到尾都不许拦截。
                parent?.requestDisallowInterceptTouchEvent(true)
                tracker.down(event.x, event.y, event.eventTime, event.pointerCount)
                if (event.pointerCount == 1) scheduleLongPress()
                markPointer(event.x, event.y)
                return true
            }
            MotionEvent.ACTION_POINTER_DOWN -> {
                // 第二根手指落下：撤销长按定时器，交给判定器决定捏合还是滚动。
                cancelLongPressTimer()
                tracker.down(
                    centroidX(event), centroidY(event), event.eventTime,
                    event.pointerCount, spanOf(event),
                )
                markPointer(centroidX(event), centroidY(event))
                return true
            }
            MotionEvent.ACTION_MOVE -> {
                // 一旦移动，长按就不再成立（判定器自己也会按阈值复核）。
                tracker.move(
                    centroidX(event), centroidY(event), event.pointerCount, spanOf(event),
                )
                markPointer(centroidX(event), centroidY(event))
                return true
            }
            MotionEvent.ACTION_POINTER_UP -> {
                // 抬起的是副指：剩余手指数交给判定器，≥1 时保持当前手势状态不误判成 tap。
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

    private fun markPointer(x: Float, y: Float) {
        lastX = x.coerceIn(0f, width.toFloat())
        lastY = y.coerceIn(0f, height.toFloat())
        invalidate()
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
