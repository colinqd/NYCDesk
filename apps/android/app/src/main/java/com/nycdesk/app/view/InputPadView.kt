package com.nycdesk.app.view

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.view.MotionEvent
import android.view.View
import com.nycdesk.app.input.TouchGestureTracker
import kotlin.math.hypot
import kotlin.math.roundToInt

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
 *   - [onPoint]       —— 指尖落在**画面内**的归一化坐标（直接点击/拖画面模式用）
 *   - [onMove]        —— 手指**相对位移**（单位：本 View 像素，直接点击/拖画面模式用）
 *   - [onPointDelta]  —— 手指**相对位移**（单位：已乘增益的远端物理像素，触摸板模式用）
 *   - [onButton]     —— 鼠标按键 down/up，带归一化落点（直接点击模式用）
 *   - [onButtonAtCursor] —— 鼠标按键 down/up，**不带落点**（触摸板模式用）
 *   - [onWheel]      —— 滚轮，delta 为 120 的整数倍，正值 = 向上滚
 *   - [onZoom]       —— 双指捏合的本地缩放倍数（不改远端，只改画面摆放与落点映射）
 *   - [onRelease]    —— 手势被取消且当时确实按着键时才触发（语义 = ReleaseAll）；
 *                       **不**在每次 ACTION_UP 无条件下发，否则会把远端按键状态全部撤销。
 */
class InputPadView(context: Context) : View(context) {
    /** 上次打到日志里的采集板矩形（屏幕坐标），只在变化时打，避免每帧刷屏。 */
    private var lastLoggedRect: String? = null

    /**
     * 布局变化时把**屏幕坐标**记一行日志。
     *
     * 为什么从控件自己打：真机 E2E 原先用 `uiautomator dump` 找 content-desc，
     * 但 30fps 视频下 dump 必然取不到 idle state，而且采集板在 ScrollView 里——
     * 滚动后位置会变，拿旧坐标点下去就落到别处（真机实测：`MouseButton=0`）。
     * 控件自己报的坐标永远与当前布局一致。
     */
    override fun onLayout(changed: Boolean, left: Int, top: Int, right: Int, bottom: Int) {
        super.onLayout(changed, left, top, right, bottom)
        val loc = IntArray(2)
        getLocationOnScreen(loc)
        val rect = "${loc[0]},${loc[1]},${loc[0] + width},${loc[1] + height}"
        if (rect != lastLoggedRect) {
            lastLoggedRect = rect
            android.util.Log.i("NYCDESK", "pad_rect=$rect")
        }
    }
    /** 光标移动：x/y 已归一化到 0..10000。（直接点击、拖画面模式用） */
    var onPoint: ((x: Int, y: Int) -> Unit)? = null

    /**
     * 光标**相对位移**：dx/dy 是远端物理像素增量（触摸板模式用）。
     *
     * 为什么不复用 [onPoint]：触摸板的语义是「手指走了多少，光标就走多少」，
     * 位移量与被按区域的绝对位置无关。用绝对坐标表达触摸板，结果必然是不跟手、
     * 且落点随按下的位置漂移（见 [TouchGestureTracker] 类注释）。
     */
    var onPointDelta: ((dx: Int, dy: Int) -> Unit)? = null

    /**
     * 操作模式。
     *
     * - [Touchpad]：输入板是**触摸板**，手指位移 → 远端光标位移。适合精确定位（默认）。
     * - [Direct]：输入板是**远端画面的缩小版**，点哪远端的哪就亮哪。适合点大按钮/随便点。
     *
     * 两者手势集合相同，只有「移动量怎么解释」不同，所以在同一套判定器上切模式即可，
     * 不需要两套 View，也不会出现两套阈值。
     */
    enum class Mode { Touchpad, Direct }

    /** 当前模式；切换时清掉长按意图并重绘提示。 */
    var mode: Mode = Mode.Touchpad
        set(value) {
            if (field == value) return
            field = value
            lastX = -1f
            lastY = -1f
            invalidate()
        }

    /**
     * 触摸板灵敏度：手指每走 1 本 View 像素，远端光标走多少远端像素。
     *
     * 由上层按「采集板宽 / 远端画面宽」反算注入，保证手指扫过整块板 \(\approx\) 光标扫过整个远端画面；
     * 但这只是粗略参考，手感最终取决于注入值（2.0 时手指走 1px 光标走 2px，适合 4K 缩放）。
     */
    var pointerGain: Float = 1f

    /** 手指相对位移：dx/dy 是**本 View 像素增量**（直接点击/拖画面模式用）。 */
    var onMove: ((dx: Float, dy: Float) -> Unit)? = null

    /** 鼠标按键：x/y 已归一化；down=true 按下，false 抬起。（直接点击模式用） */
    var onButton: ((button: String, x: Int, y: Int, down: Boolean) -> Unit)? = null

    /**
     * 触摸板模式的按键：**不带坐标**，语义是「在远端当前光标处按下/抬起」。
     *
     * 为什么必须分开：协议里 mouse_button 的 x_norm/y_norm 会让 host 先移动光标再按键
     * （`input_pipeline.cpp` 把坐标写进同一帧）。触摸板模式下手指位置与远端光标位置毫无关系，
     * 若把手指坐标塞进去，每一次点击都会先把光标拽到别处再按 —— 这正是"点不准"的直接原因。
     */
    var onButtonAtCursor: ((button: String, down: Boolean) -> Unit)? = null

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

    /**
     * 丢弃进行中的手势（切模式时调用）。
     *
     * 为什么要这个：用户是按着手指去点模式切换按钮的，切换那一刻这根手指仍在板上。
     * 旧模式下的判定状态（是否已越过拖动阈值、长按是否已成立）继续存在，就会把
     * 「刚切过去的那一下」解释成上一个模式的语义——切到触摸板时一次残留的 tap 会在
     * 远端多按一下左键不移开，切到直接点击时又会把光标拽回残留的 lastX/lastY。
     */
    fun cancelGesture() {
        cancelLongPressTimer()
        tracker.cancel()
        lastX = -1f
        lastY = -1f
        invalidate()
    }

    private val longPressRunnable = Runnable {
        longPressScheduled = false
        if (tracker.longPressFired()) {
            // 长按已成立：金色描边提示「右键已按下」，抬手时自动消失。
            invalidate()
        }
    }

    init {
        // 手势判定结果 → 上层回调（位移在这里换算成「远端像素增量」，判定器只认本 View 像素）。
        tracker.onMove = { dx, dy ->
            lastX = (lastX + dx).coerceIn(0f, width.toFloat())
            lastY = (lastY + dy).coerceIn(0f, height.toFloat())
            when (mode) {
                // 触摸板：位移直接换算成远端像素增量交给上层，落点由远端自己的光标决定。
                Mode.Touchpad -> onPointDelta?.invoke((dx * pointerGain).roundToInt(), (dy * pointerGain).roundToInt())
                // 直接点击 / 拖画面：交的是本 View 内的指尖位置，上层自己映射到画面。
                // 归一化放在上层做（它还要问 viewport），这里只给像素。
                Mode.Direct -> onMove?.invoke(lastX, lastY)
            }
            invalidate()
        }
        tracker.onButton = { button, x, y, down ->
            // 落点口径：触摸板模式下「点」= 在当前远端光标处按下，不带坐标（坐标是相对语义的产物，
            // 硬塞一个绝对量进去只会把光标拽走）；直接点击模式下才真的按指尖位置定位。
            if (mode == Mode.Direct) {
                val point = normalize(x, y)
                if (point != null) onButton?.invoke(button, point.first, point.second, down)
            } else {
                onButtonAtCursor?.invoke(button, down)
            }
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
        if (lastX >= 0f && mode == Mode.Direct) {
            // 直接点击模式：指尖就是落点，画一个点告诉用户「会点在这里」。
            // 触摸板模式**不画**：那里画的是手指位置，与远端光标位置无关，画出来只会让人
            // 误以为远端光标在手指底下 —— 这恰恰制造了「看不见鼠标在哪」的错觉。
            canvas.drawCircle(lastX, lastY, dip(6f), dotPaint)
        }
        if (tracker.isButtonHeld) {
            // 某个键处于按住状态：画在可视区中部做提示，不指向任何落点。
            canvas.drawCircle(w / 2f, h / 2f, dip(10f), ringPaint)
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
