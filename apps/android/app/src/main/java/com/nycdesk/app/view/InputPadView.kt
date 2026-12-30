package com.nycdesk.app.view

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.os.SystemClock
import android.view.MotionEvent
import android.view.View
import com.nycdesk.app.input.TouchGestureTracker
import java.util.Locale
import kotlin.math.hypot

/**
 * 会话的**输入面**：覆盖在远端画面上的透明触摸层。
 *
 * 它不再是一块独立的输入板 —— 与画面合成一块之后，手指落在画面上操作就没有第二块区域，
 * 也没有框、没有边距。几何与视频共用同一个 [RemoteViewport]：归一化基准是**画面内容矩形**
 * （含黑边时只取画面那部分），所以「看见的画面角」与「点到的远端角」永远是同一个点。
 *
 * 职责边界：只做「触摸手势 → 鼠标语义」与坐标归一化（0..10000），**不**构造协议消息、
 * **不**发包、**不**做注入，也不知道当前是绝对定位还是相对位移——那是上层（会话层）的事。
 * 上层拿到的是三个语义明确的回调：
 *
 *   - [onTrack]  —— 指尖**位置**（本 View 像素）。绝对定位用：手指在哪，远端光标就在哪。
 *   - [onMove]   —— 手指**位移**（本 View 像素）。相对位移用：手指走了多少，光标就走多少。
 *   - [onButton] —— 鼠标按键 down/up，带归一化落点；**位置由 [onTrack] 负责，
 *                   按键帧本身在宿主侧不移动光标**（见 `input_pipeline.cpp` 的 MouseButton 分支）。
 *
 * 手势判定本身放在纯 Kotlin 的 [TouchGestureTracker]（无 android.* 依赖，可 JVM 单测），
 * 本类只负责：把 MotionEvent 的多指信息喂给它、把像素坐标归一化、画最少的视觉反馈。
 */
class InputPadView(context: Context) : View(context) {
    /** 上次打到日志里的输入面矩形（屏幕坐标），只在变化时打，避免每帧刷屏。 */
    private var lastLoggedRect: String? = null

    /**
     * 布局变化时把**屏幕坐标**记一行日志。
     *
     * 为什么从控件自己打：真机 E2E 原先用 `uiautomator dump` 找 content-desc，
     * 但 30fps 视频下 dump 必然取不到 idle state。控件自己报的坐标永远与当前布局一致，
     * 也把「转屏后输入面跟着变」这件事留成可查的证据。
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

    /** 指尖位置（本 View 像素，单指按下期间每帧）：绝对定位语义用。 */
    var onTrack: ((x: Float, y: Float) -> Unit)? = null

    /** 手指位移（本 View 像素增量）：相对位移语义用。 */
    var onMove: ((dx: Float, dy: Float) -> Unit)? = null

    /**
     * 鼠标按键：x/y 已归一化到画面内容矩形（0..10000）；down=true 按下。
     * [fromDoubleTap] = 这一下是双击的第二下（手势层判定，DESK-05），
     * 发送层据此省掉第二次定位帧，让 Windows 合成双击。
     */
    var onButton: ((button: String, x: Int, y: Int, down: Boolean, fromDoubleTap: Boolean) -> Unit)? = null

    /** 滚轮：delta 为 120 的倍数（正 = 向上滚）；x/y 为滚轮发生时的归一化光标位置。 */
    var onWheel: ((delta: Int, x: Int, y: Int) -> Unit)? = null

    /**
     * 单击（直连模式「点画面弹键盘」用）：判定器只在单击这条路上触发它，
     * 拖动/长按/锁存都不算 —— 见 [TouchGestureTracker.onTap]。
     */
    var onTap: ((x: Float, y: Float) -> Unit)? = null

    /** 横向滚轮（schema_rev 11）：delta 为 120 的倍数（正 = 内容右移）；坐标口径同 [onWheel]。 */
    var onHWheel: ((delta: Int, x: Int, y: Int) -> Unit)? = null

    /**
     * 双指平移本端视口的位移（本 View 像素，方向与手指一致）。
     *
     * 只有双指拖动会走到这里：单指永远驱动远端光标，平移视口并入双指手势
     * （放大后单指滑动仍然要能移光标 —— 用户的原话是「缩放后不再能跟随」）。
     */
    var onPan: ((dx: Float, dy: Float) -> Unit)? = null

    /**
     * 本地缩放：factor 为相对上一次的倍数，锚点 (focusX, focusY) 是本 View 像素坐标。
     *
     * 缩放是**本端**行为（只改画面摆放与落点映射），不发任何协议消息——远端分辨率没变。
     */
    var onZoom: ((focusX: Float, focusY: Float, factor: Float) -> Unit)? = null

    /**
     * 双指拖动是平移本端视口还是滚远端页面：由宿主按「放大到有得挪了吗」每帧同步。
     *
     * 单指**不再**受任何模式影响 —— 它在任何缩放级别下都只移动远端光标（2026-12-02 用户原话：
     * 「放大缩小后失去了鼠标实时跟随，需要恢复」）。视口平移的入口是边缘拖动与双指平移。
     */
    var panMode: Boolean
        get() = tracker.twoFingerPansViewport
        set(value) {
            if (tracker.twoFingerPansViewport == value) return
            tracker.twoFingerPansViewport = value
        }

    /** 滚轮灵敏度（0.5–3.0）；持久化在宿主侧，这里只做转发。 */
    var wheelSensitivity: Float
        get() = tracker.wheelSensitivity
        set(value) {
            tracker.wheelSensitivity = value
        }

    /**
     * 手指全部离屏（正常抬手或手势被取消）：橡皮筋回弹要等到这一刻才开始收。
     *
     * 拖动途中由位移驱动收，会和手指抢同一段位移（手指每帧加 1/3、回弹每帧收 35%），
     * 结果是「拖到边也看不到弹性、抬手只闪一下」——弹簧语义本来就该在松手那一刻开始。
     */
    var onGestureEnd: (() -> Unit)? = null

    /** 此刻屏上的手指数（边缘自动平移用它判断「还是不是单指在移光标」）。 */
    val activePointers: Int get() = tracker.pointerCount

    /**
     * 「全释放」回调：仅在手势被系统取消（ACTION_CANCEL）且当时确实按着键时触发。
     *
     * 按键的按下/抬起由 [onButton] 精确配对，ReleaseAll 只作为异常收尾的兜底。
     */
    var onRelease: (() -> Unit)? = null

    /**
     * 画面几何：由会话层注入，与视频视图共用同一份状态。
     *
     * 必须与视频用同一块内容矩形，否则视频一出现黑边，输入面上的「画面角落」和视频里的
     * 角落就不是同一个点了——用户按看见的画面点，落点却偏了一段黑边。
     */
    var viewport: RemoteViewport? = null

    /**
     * 是否在画面左上角画手势诊断（默认关）。
     *
     * 为什么要它能开：用户能提供的只有一句「双指拖动滚不动」，而判定成缩放/平移/未定
     * 与「判成滚动但格数一直是 0」是完全不同的三件事。把判定、两个进度和已发格数摆在
     * 画面上，他复现一次截图就能把问题定位到层，不用来回猜「他是不是处在放大态」。
     */
    var showGestureDiag: Boolean = false
        set(value) {
            if (field == value) return
            field = value
            invalidate()
        }

    /**
     * 是否在指尖处画一个按压提示环。
     *
     * 只在**绝对定位**语义下打开：那时指尖就是远端光标的位置，画出来是诚实的提示；
     * 相对位移语义下指尖位置与光标毫无关系，画上去只会让人误以为光标在手指底下。
     */
    var showFingerFeedback: Boolean = false

    /**
     * 外部锁存的鼠标键（工具条锁存键 / 浮动面板）："Left"/"Middle"/"Right"，null = 没有。
     *
     * 它有两个用途，都不是「告诉界面按钮亮不亮」那种纯装饰：
     *   * 判定器据此**不补发第二个 down**（键已经由锁存按住，拖动只发位移）；
     *   * 按住时在指尖画环，告诉用户「现在拖就是那个键的拖动」。
     */
    var latchedButton: String? = null
        set(value) {
            if (field == value) return
            field = value
            tracker.latchedButton = value
            invalidate()
        }

    private val density = resources.displayMetrics.density
    private val tracker = TouchGestureTracker(
        longPressTimeoutMs = TouchGestureTracker.DEFAULT_LONG_PRESS_TIMEOUT_MS,
        tapSlopPx = TouchGestureTracker.DEFAULT_TAP_SLOP_DP * density,
        wheelStepPx = TouchGestureTracker.DEFAULT_WHEEL_STEP_DP * density,
        wheelUnit = TouchGestureTracker.DEFAULT_WHEEL_UNIT,
        pinchSlopPx = TouchGestureTracker.DEFAULT_PINCH_SLOP_DP * density,
        pinchDeadZonePx = TouchGestureTracker.DEFAULT_PINCH_DEAD_ZONE_DP * density,
    )

    private val diagPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.parseColor("#E6EDF3")
        textSize = dip(11f)
    }
    private val diagBackground = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.parseColor("#CC0D1117")
    }

    private val ringPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.parseColor("#D29922")
        style = Paint.Style.STROKE
        strokeWidth = dip(2f)
    }
    private var lastX = -1f
    private var lastY = -1f

    /** 长按定时器是否已排上（避免重复 post）。 */
    private var longPressScheduled = false

    /**
     * 抬手惯性驱动：每帧问判定器「到此刻一共该发多少格」，由它自己补齐增量。
     *
     * 用 postOnAnimation 而不是固定 sleep：掉帧时下一次调用会把差额一次补上，
     * 而固定间隔的定时器在掉帧时会算错时间轴（内容一卡一卡地走）。
     */
    private val inertiaTicker = object : Runnable {
        override fun run() {
            inertiaScheduled = false
            if (tracker.advanceInertia(SystemClock.uptimeMillis())) {
                scheduleInertia()
            } else {
                // 惯性收尾：打一行总账。验收要的是「这一甩一共滚了几格」，而惯性发生在抬手之后，
                // 探针那条注入摘要读不到它 —— 只有这里能给出完整数字。
                val d = tracker.diag()
                android.util.Log.i(
                    "NYCDESK",
                    "gesture_out=inertia_done wheel=${d.wheelNotches} hwheel=${d.hWheelNotches}",
                )
                if (showGestureDiag) invalidate()
            }
        }
    }
    private var inertiaScheduled = false

    private fun scheduleInertia() {
        if (inertiaScheduled) return
        inertiaScheduled = true
        postOnAnimation(inertiaTicker)
    }

    /** 停掉惯性并撤掉驱动：再次触摸、手势取消、控件离开窗口时都要走这里。 */
    private fun cancelInertia() {
        inertiaScheduled = false
        removeCallbacks(inertiaTicker)
        tracker.stopInertia()
    }

    /**
     * 丢弃进行中的手势（切模式/断连时调用）。
     *
     * 为什么要这个：用户是按着手指去点模式切换按钮的，切换那一刻这根手指仍在输入面上。
     * 旧模式下的判定状态（是否已越过拖动阈值、长按是否已成立）继续存在，就会把
     * 「刚切过去的那一下」解释成上一个模式的语义。
     */
    fun cancelGesture() {
        cancelLongPressTimer()
        cancelInertia()
        tracker.cancel()
        lastX = -1f
        lastY = -1f
        invalidate()
    }

    private val longPressRunnable = Runnable {
        longPressScheduled = false
        if (tracker.longPressFired()) {
            // 长按已成立：金色环提示「现在抬手是右键、开始移动是拖动」，抬手或移动后消失。
            invalidate()
        }
    }

    init {
        // 位置与位移分开接：位置来自 tracker.onTrack，位移来自 tracker.onMove，
        // 两者单位相同（本 View 像素）但语义不同，混用一次就会产生「点一下就偏」。
        tracker.onTrack = { x, y ->
            lastX = x
            lastY = y
            onTrack?.invoke(x, y)
            invalidate()
        }
        tracker.onMove = { dx, dy -> onMove?.invoke(dx, dy) }
        tracker.onPan = { dx, dy -> onPan?.invoke(dx, dy) }
        tracker.onButton = { button, x, y, down, fromDoubleTap ->
            val point = normalize(x, y)
            if (point != null) onButton?.invoke(button, point.first, point.second, down, fromDoubleTap)
            invalidate()
        }
        tracker.onWheel = { delta, x, y ->
            val point = normalize(x, y)
            if (point != null) onWheel?.invoke(delta, point.first, point.second)
        }
        tracker.onHWheel = { delta, x, y ->
            val point = normalize(x, y)
            if (point != null) onHWheel?.invoke(delta, point.first, point.second)
        }
        tracker.onZoom = { x, y, factor ->
            onZoom?.invoke(x, y, factor)
            invalidate()
        }
        tracker.onTap = { x, y -> onTap?.invoke(x, y) }
        tracker.onRelease = { onRelease?.invoke() }
        // 定性那一刻落一行日志：onWheel/onZoom 只在真发帧时响，照不出「被判成缩放所以没有滚轮」
        // 这一层，而这正是 2026-11-28 用户报「双指拖动滚不动」的最可能形态。
        tracker.onDecide = { verdict, pinch, scroll ->
            android.util.Log.i(
                "NYCDESK",
                "gesture_out=decide verdict=${verdict.name.lowercase(Locale.US)}" +
                    " pinch=${twoDecimals(pinch)} scroll=${twoDecimals(scroll)}",
            )
            if (showGestureDiag) invalidate()
        }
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

    /**
     * 双指间距（像素）；**只有恰好两指时**才给值。
     *
     * 双指之外不给：四指通道的输入是「四指中点」，间距对它没有意义，
     * 喂进去只会让上一层的判定代码多一个「要不要看它」的分支。
     */
    private fun spanOf(event: MotionEvent): Float {
        if (event.pointerCount != 2) return TouchGestureTracker.NO_SPAN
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
        if (showGestureDiag) drawDiag(canvas)
        // 输入面本身**不画任何框线**：画面就是它，多画一根线就是把「一块屏」又切回两块。
        // 唯一的绘制是按住状态下的指尖提示环（只在绝对定位语义下有意义）。
        if (!showFingerFeedback) return
        if (lastX < 0f || lastY < 0f) return
        if (!tracker.isButtonHeld) return
        canvas.drawCircle(lastX, lastY, dip(18f), ringPaint)
    }

    /**
     * 诊断叠加层：一行字，左上角，深底浅字。
     *
     * 画在**输入面自己**身上而不是另加一个 View：它与手势判定同源同帧，不会出现
     * 「界面说滚动、判定其实是缩放」这种两处各自推算的漂移。
     */
    private fun drawDiag(canvas: Canvas) {
        // 两行：第一行是「通道 + 判定」（我走的是哪条路、被判成什么），
        // 第二行是依据与已发格数。挤成一行会超出半屏宽，反而更难读。
        val diag = tracker.diag()
        val lines = listOf(diag.channelLine(), diag.detailLine())
        diagPaint.textSize = dip(11f)
        val pad = dip(6f)
        val width = lines.maxOf { diagPaint.measureText(it) } + pad * 2
        val lineHeight = diagPaint.textSize + dip(2f)
        canvas.drawRect(0f, 0f, width, lineHeight * lines.size + pad * 2, diagBackground)
        lines.forEachIndexed { index, line ->
            canvas.drawText(line, pad, pad + lineHeight * (index + 1) - dip(2f), diagPaint)
        }
    }

    private fun twoDecimals(value: Float): String = String.format(Locale.US, "%.2f", value)

    /** 判定现场快照：调试探针（[com.nycdesk.app.DebugGestureProbe]）与验收脚本读它，与叠加层同源。 */
    fun currentDiag(): com.nycdesk.app.input.GestureDiag = tracker.diag()

    /** 打开诊断时每一帧触摸都要重画：不然屏幕上的判定会停在上一根手指抬起时的样子。 */
    private fun touchHandled(): Boolean {
        if (showGestureDiag) invalidate()
        return true
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                // 输入面铺在整块会话区域上，父容器不许中途拦截：一旦被抢走，手势会收到
                // ACTION_CANCEL，光标挪一下就断，手指还在动却没反应。
                parent?.requestDisallowInterceptTouchEvent(true)
                // 手指一落下就掐掉惯性：用户的手已经在画面上了，内容还在自己走会「抢」不动。
                cancelInertia()
                tracker.down(event.x, event.y, event.eventTime, event.pointerCount)
                // 锁存开关已经按着某个键时，长按逻辑让位：那根手指的意图是「拖那个键」，
                // 再排一次长按定时器就会在拖动途中多出一次右键单击（判定器还会再拦一次，
                // 两道都在是有意的：定时器没必要空转）。
                if (event.pointerCount == 1 && latchedButton == null) scheduleLongPress()
                return touchHandled()
            }
            MotionEvent.ACTION_POINTER_DOWN -> {
                // 第二根手指落下：撤销长按定时器，交给判定器决定捏合还是滚动。
                cancelLongPressTimer()
                tracker.down(
                    centroidX(event), centroidY(event), event.eventTime,
                    event.pointerCount, spanOf(event),
                )
                return touchHandled()
            }
            MotionEvent.ACTION_MOVE -> {
                // 一旦移动，长按就不再成立（判定器自己也会按阈值复核）。
                tracker.move(
                    centroidX(event), centroidY(event), event.pointerCount, spanOf(event),
                    event.eventTime,
                )
                return touchHandled()
            }
            MotionEvent.ACTION_POINTER_UP -> {
                // 抬起的是副指：剩余手指数交给判定器，≥1 时保持当前手势状态不误判成 tap。
                tracker.up(event.x, event.y, event.eventTime, event.pointerCount - 1)
                return touchHandled()
            }
            MotionEvent.ACTION_UP -> {
                cancelLongPressTimer()
                tracker.up(event.x, event.y, event.eventTime, 0)
                // 抬手有可能甩出惯性（判定器自己按末速度决定发不发）。
                if (tracker.isInertiaActive) scheduleInertia()
                onGestureEnd?.invoke()
                lastX = -1f
                lastY = -1f
                invalidate()
                return touchHandled()
            }
            MotionEvent.ACTION_CANCEL -> {
                cancelLongPressTimer()
                cancelInertia()
                tracker.cancel()
                lastX = -1f
                lastY = -1f
                invalidate()
                return touchHandled()
            }
        }
        return super.onTouchEvent(event)
    }

    private fun scheduleLongPress() {
        if (longPressScheduled) return
        longPressScheduled = true
        postDelayed(longPressRunnable, tracker.longPressTimeoutMs)
    }

    private fun cancelLongPressTimer() {
        if (!longPressScheduled) return
        longPressScheduled = false
        removeCallbacks(longPressRunnable)
    }

    override fun onDetachedFromWindow() {
        cancelLongPressTimer()
        cancelInertia()
        super.onDetachedFromWindow()
    }
}
