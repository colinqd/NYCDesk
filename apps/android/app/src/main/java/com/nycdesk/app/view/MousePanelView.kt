package com.nycdesk.app.view

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import android.graphics.drawable.GradientDrawable
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.widget.FrameLayout
import android.widget.TextView
import com.nycdesk.app.input.MouseButtons
import com.nycdesk.app.input.WheelFeel
import com.nycdesk.app.input.WheelRepeat
import kotlin.math.roundToInt

/**
 * 浮动鼠标控制器：**画成一只鼠标**的小面板（对着 ToDesk 那种浮动鼠标的物理直觉做的）。
 *
 * 布局（全部来自 [MousePanelLayout]，画与量共用一份常量）：
 *
 * ```
 *   ╭───────────╮      前缘是圆的
 *   │ 左 │▲│ 右 │
 *   │ 键 │中│ 键 │      中缝一条竖直滚轮槽：▲ / 中键 / ▼，槽里上下各留 2dp 间隔
 *   │    │▼│  ✕ │      ✕ = 关闭（全部释放 + 收起面板），视觉 20dp 圆点
 *   ╰──┴─────┴──╯
 *      ┊ 掌托 ┊         掌托左半是「按空白处拖动」的那块
 *   └───── 48dp 热区 ┘   热区下沿借出机体 12dp（视图比机体高，机体本身没变）
 * ```
 *
 * 为什么不放标题与状态文字：那块文字占掉了原来面板近三分之一的高度，而它们要说的事
 * （哪个键按着、这是什么东西）都能被**形状与高亮**说清：锁存时整个半边铺满状态蓝，
 * 标签同时翻成深墨；中缝的槽沿跟着换成强调色。用户嫌「面板太大」，面积优先从文字上省。
 *
 * 配色与它必须满足的对比度判据在 [MousePanelPalette] 里（含白色/纯黑两种极端背景的实算值）。
 * 这里只负责把那些颜色铺到正确的几何上：机身半透明 → 中缝底板 → 两瓣/中键 → 分隔线 → 锁存态。
 *
 * 三颗锁存键的状态**不在这里**：这里只把 [renderLatched] 传进来的 `held` 投影成亮灭，
 * 真值在 Activity 的 ButtonLatch 里（工具条上的「按住左键/按住中键」读的是同一份），
 * 各存一份布尔就会出现「面板说按住了、工具条说松开了」。
 *
 * 本类只做界面：不发包、不知道协议 delta 是多少（由 Activity 把方向换成 `wheel` 帧）。
 *
 * 点击区域是**整个视图矩形**（机体 + 关闭热区借出的那条带），外框四个空角也算面板：
 * 把它们还给画面听起来更精细，代价却是「手指落在看得见的面板边缘附近，那一下却穿到远端
 * 画面上，点中了谁也不知道」——用户 2026-11-28 报的「点关闭点空了，远端弹出右键菜单」
 * 就是这么来的。宁可让空角吞掉一次点击（什么都不发生），也不让面板的边角变成「点画面」。
 *
 * 关闭按钮为什么在右后角、为什么热区要伸出机体：机体 112×136 里塞满了两瓣、中键与箭头，
 * 体内**没有任何** 48×48 的空矩形（[MousePanelLayout.CLOSE_DP] 的注释里有栅格实测数）。
 * 右后角是唯一「往体外借一条也压不到功能」的位置：▼ 的下沿正好在热区上沿，右瓣只被压到
 * 底部 4dp（那一段本来就被轮廓收窄裁掉大半）。
 */
class MousePanelView(context: Context) : FrameLayout(context) {

    /** 三颗锁存键之一被点了一下（切换锁存）。 */
    var onToggleButton: ((String) -> Unit)? = null

    /** 右后角那个 ✕：松开所有被锁存的键并收起面板（由 Activity 决定两件事的顺序）。 */
    var onClose: (() -> Unit)? = null

    /** 出了一格滚轮：参数是 [WheelFeel.NOTCH_UP] / [WheelFeel.NOTCH_DOWN]。 */
    var onWheelNotch: ((Int) -> Unit)? = null

    private val density = resources.displayMetrics.density
    private val outline = Path()
    private val slotRect = RectF()
    private val leftLobeRect = RectF()
    private val rightLobeRect = RectF()
    private val middleRect = RectF()
    private val upRect = RectF()
    private val downRect = RectF()

    private val bodyPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = MousePanelPalette.BODY_ARGB }
    private val channelPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = MousePanelPalette.CHANNEL_ARGB }
    private val fillPaint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val outerStrokePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeWidth = dpF(FloatingToolbar.STROKE_DP.toFloat())
        color = MousePanelPalette.OUTER_STROKE_ARGB
    }
    private val separatorPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeWidth = dpF(MousePanelPalette.SEPARATOR_DP)
        color = MousePanelPalette.SEPARATOR_ARGB
    }
    private val latchEdgePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeWidth = dpF(MousePanelPalette.SEPARATOR_DP)
        color = MousePanelPalette.LATCH_EDGE_ARGB
    }

    /** 当前被锁住的键（只用来决定哪里铺状态蓝，真值在 Activity 的 ButtonLatch 里）。 */
    private var latchedButton: String? = null

    /** 正被按住（连续滚动中）的那枚箭头，null = 没按住。 */
    private var activeArrow: Int? = null

    private val buttonViews = LinkedHashMap<String, TextView>()
    private val arrowViews = LinkedHashMap<Int, TextView>()

    private val handler = Handler(Looper.getMainLooper())
    private var holdDirection = 0
    private var holdStartedAt = 0L
    private var holdEmitted = 0
    private var holding = false
    private val repeatTick = Runnable { pumpHold() }

    init {
        // 自绘底色：背景不能再是 GradientDrawable（那是矩形），整块轮廓由 onDraw 画。
        setWillNotDraw(false)
        setBackgroundColor(Color.TRANSPARENT)

        for (button in MousePanelLayout.BUTTONS) {
            val box = when (button) {
                MouseButtons.LEFT -> MousePanelLayout.leftHalf()
                MouseButtons.RIGHT -> MousePanelLayout.rightHalf()
                else -> MousePanelLayout.middleButton()
            }
            // 底色与边框都画在面板自己的 onDraw 上：两瓣要贴着机身边缘（被轮廓裁切），
            // 用子控件的圆角背景反而会在机身圆角处露出一圈方角。
            val view = TextView(context).apply {
                text = MouseButtons.panelVisual(button, null).label
                textSize = 13f
                gravity = Gravity.CENTER
                setTextColor(MousePanelPalette.LABEL_ARGB)
                isClickable = true
                isFocusable = true
                layoutParams = frameParams(box)
                setOnClickListener { onToggleButton?.invoke(button) }
            }
            buttonViews[button] = view
            addView(view)
        }

        for (direction in listOf(WheelFeel.NOTCH_UP, WheelFeel.NOTCH_DOWN)) {
            val view = TextView(context).apply {
                text = if (direction > 0) "▲" else "▼"
                textSize = 13f
                gravity = Gravity.CENTER
                setTextColor(MousePanelPalette.LABEL_ARGB)
                isClickable = true
                isFocusable = true
                layoutParams = frameParams(
                    if (direction > 0) MousePanelLayout.upArrow() else MousePanelLayout.downArrow(),
                )
                contentDescription = if (direction > 0) {
                    "滚轮向上（点一下一格，按住连续滚动）"
                } else {
                    "滚轮向下（点一下一格，按住连续滚动）"
                }
                setOnTouchListener { _, event -> handleArrowTouch(direction, event) }
                // 读屏软件的双击不走触摸事件，得有一条自己的路；语义与轻点一致：一格。
                setOnClickListener { fireNotch(direction) }
            }
            arrowViews[direction] = view
            addView(view)
        }

        addView(buildCloseIcon())
    }

    /**
     * 右后角的关闭圆点。
     *
     * 为什么只画 20dp、可点区域却是 48dp：**好点靠热区，不靠把图标画大**。图标画大了会
     * 压住右瓣与滚轮槽，而用户要的是「点得着」；48dp 的热区由 [closeZone] 给出，
     * 落在里面的点由 Activity 的背景点击判定接住（见 [onClose]），图标本身不接收触摸 ——
     * 这样热区里那些「画在键上」的部分仍然归键，谁也不抢谁。
     */
    private fun buildCloseIcon(): TextView = TextView(context).apply {
        text = "✕"
        textSize = 11f
        gravity = Gravity.CENTER
        setTextColor(MousePanelPalette.LABEL_ARGB)
        background = GradientDrawable().apply {
            shape = GradientDrawable.OVAL
            setColor(MousePanelPalette.CHANNEL_ARGB)
            setStroke(dpF(MousePanelPalette.SEPARATOR_DP).roundToInt(), MousePanelPalette.SEPARATOR_ARGB)
        }
        // 不接触摸：触摸交给面板背景的点击判定，热区才能大于图标、又不会盖住旁边的键。
        isClickable = false
        isFocusable = false
        layoutParams = frameParams(MousePanelLayout.closeIcon())
        contentDescription = "关闭鼠标面板：松开所有被锁存的鼠标键并收起面板"
    }

    /**
     * 背景上的一次轻点（按下后没有拖动就抬手）：落在关闭热区里就收起面板。
     *
     * 返回 true 表示这一下被面板吃掉了（调用方据此不再 performClick）。
     * 触摸是视图像素、热区是 dp，换算只在这里做一次 —— 两套单位在别处混用就会
     * 出现「图标在这儿、热区在那儿」的偏移，而这种偏移只有用手指才试得出来。
     */
    fun tryBackgroundTap(xPx: Float, yPx: Float): Boolean {
        if (density <= 0f) return false
        if (!MousePanelLayout.closeZone().contains(xPx / density, yPx / density)) return false
        onClose?.invoke()
        return true
    }

    // ------------------------------------------------------------------ 状态投影

    /** 把 Activity 里的 `ButtonLatch.held` 投影到三颗键的亮灭上（文字颜色跟着翻转）。 */
    fun renderLatched(held: String?) {
        for ((button, view) in buttonViews) {
            val visual = MouseButtons.panelVisual(button, held)
            // 状态蓝上的字要换深墨：浅字压在 #3D8BFD 上只有 2.99:1（见 MousePanelPalette）。
            view.setTextColor(if (visual.latched) MousePanelPalette.LATCH_INK_ARGB else MousePanelPalette.LABEL_ARGB)
            view.contentDescription = MouseButtons.shortLabel(button) + "锁存" +
                if (visual.latched) "（已按住，点一下松开）" else ""
        }
        if (latchedButton != held) {
            latchedButton = held
            invalidate()
        }
    }

    /**
     * 尺寸完全由 [MousePanelLayout] 决定（宽高都是面板自己画出来的轮廓外框），
     * 所以在测量阶段直接给死数 —— 让子控件的绝对定位去撑开宽度只会引入取整误差。
     * 子控件仍要走一遍 FrameLayout 的测量：面板自己不调 `measureChildren` 的话，
     * 六颗键会以 0×0 落位（不画、也点不到），而面板本身看起来完全正常。
     */
    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val width = dpF(MousePanelLayout.WIDTH_DP.toFloat()).roundToInt()
        // 高度比机体多一条 [MousePanelLayout.CLOSE_OVERHANG_DP]：那条带是关闭热区借出来的
        // 触摸面积，画面上什么都没有（机体轮廓仍按 HEIGHT_DP 画）。
        val height = dpF(MousePanelLayout.VIEW_HEIGHT_DP.toFloat()).roundToInt()
        super.onMeasure(
            MeasureSpec.makeMeasureSpec(width, MeasureSpec.EXACTLY),
            MeasureSpec.makeMeasureSpec(height, MeasureSpec.EXACTLY),
        )
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        // 轮廓按**机体**尺寸建：视图比机体高一条关闭热区的借出带，那条带不画任何东西。
        buildOutline(
            dpF(MousePanelLayout.WIDTH_DP.toFloat()),
            dpF(MousePanelLayout.HEIGHT_DP.toFloat()),
        )
        slotRect.set(rectOf(MousePanelLayout.slot()))
        leftLobeRect.set(rectOf(MousePanelLayout.leftHalf()))
        rightLobeRect.set(rectOf(MousePanelLayout.rightHalf()))
        middleRect.set(rectOf(MousePanelLayout.middleButton()))
        upRect.set(rectOf(MousePanelLayout.upArrow()))
        downRect.set(rectOf(MousePanelLayout.downArrow()))
    }

    /** 轮廓路径：前缘圆角 → 右侧直边 → 收窄 → 后缘圆角 → 左侧镜像。与 [MousePanelLayout.edgesAt] 一一对应。 */
    private fun buildOutline(w: Float, h: Float) {
        val f = dpF(MousePanelLayout.FRONT_RADIUS_DP.toFloat())
        val r = dpF(MousePanelLayout.REAR_RADIUS_DP.toFloat())
        val t = dpF(MousePanelLayout.TAPER_DP.toFloat())
        val taperStart = dpF(MousePanelLayout.TAPER_START_DP.toFloat())
        outline.reset()
        outline.moveTo(f, 0f)
        outline.lineTo(w - f, 0f)
        outline.arcTo(RectF(w - 2f * f, 0f, w, 2f * f), 270f, 90f, false)
        outline.lineTo(w, taperStart)
        outline.lineTo(w - t, h - r)
        outline.arcTo(RectF(w - t - 2f * r, h - 2f * r, w - t, h), 0f, 90f, false)
        outline.lineTo(t + r, h)
        outline.arcTo(RectF(t, h - 2f * r, t + 2f * r, h), 90f, 90f, false)
        outline.lineTo(0f, taperStart)
        outline.lineTo(0f, f)
        outline.arcTo(RectF(0f, 0f, 2f * f, 2f * f), 180f, 90f, false)
        outline.close()
    }

    override fun onDraw(canvas: Canvas) {
        canvas.drawPath(outline, bodyPaint)
        canvas.save()
        canvas.clipPath(outline)

        // 中缝底板压在机身上：中缝与两瓣都必须是实色，否则压在白色远端上时
        // 1.5dp 分隔线会掉到 3:1 以下（实测值见 MousePanelPalette 的类注释）。
        canvas.drawRect(slotRect, channelPaint)

        // 两瓣与中键：中性灰打底，锁存时整块换成状态蓝。
        for ((button, box) in listOf(
            MouseButtons.LEFT to leftLobeRect,
            MouseButtons.RIGHT to rightLobeRect,
            MouseButtons.MIDDLE to middleRect,
        )) {
            fillPaint.color = if (latchedButton == button) MousePanelPalette.LATCH_ARGB else MousePanelPalette.LOBE_ARGB
            if (button == MouseButtons.MIDDLE) {
                canvas.drawRoundRect(box, keyRadius, keyRadius, fillPaint)
            } else {
                canvas.drawRect(box, fillPaint)
            }
        }

        // 箭头：没按住时只描边（中缝底板透出来），按住时同样铺状态蓝。
        for ((direction, box) in listOf(WheelFeel.NOTCH_UP to upRect, WheelFeel.NOTCH_DOWN to downRect)) {
            if (activeArrow == direction) {
                fillPaint.color = MousePanelPalette.LATCH_ARGB
                canvas.drawRoundRect(box, keyRadius, keyRadius, fillPaint)
            }
            canvas.drawRoundRect(box, keyRadius, keyRadius, separatorPaint)
        }

        // 分隔线：中缝左右两条竖线（瓣与中缝之间），加中键的圆角描边（中缝与按键之间）。
        val seamHalf = dpF(MousePanelPalette.SEPARATOR_DP) / 2f
        canvas.drawLine(slotRect.left + seamHalf, slotRect.top, slotRect.left + seamHalf, slotRect.bottom, separatorPaint)
        canvas.drawLine(slotRect.right - seamHalf, slotRect.top, slotRect.right - seamHalf, slotRect.bottom, separatorPaint)
        canvas.drawRoundRect(middleRect, keyRadius, keyRadius, separatorPaint)

        // 锁存块再套一圈亮描边：状态蓝与相邻中性灰有 3.72:1，这圈描边让它更「亮着」。
        val latched = latchedButton
        when (latched) {
            MouseButtons.LEFT -> canvas.drawRect(leftLobeRect, latchEdgePaint)
            MouseButtons.RIGHT -> canvas.drawRect(rightLobeRect, latchEdgePaint)
            MouseButtons.MIDDLE -> canvas.drawRoundRect(middleRect, keyRadius, keyRadius, latchEdgePaint)
        }
        canvas.restore()

        // 外圈 1dp 30% 黑描边压在子控件之上：亮起来的半边不该把机身边缘吃掉。
    }

    override fun dispatchDraw(canvas: Canvas) {
        // 子控件是矩形、机身是曲线：裁到轮廓之后，两瓣的高亮正好贴着机身边缘，
        // 像真鼠标的键一样止于机身，而不是在圆角处多出一块方角。
        canvas.save()
        canvas.clipPath(outline)
        super.dispatchDraw(canvas)
        canvas.restore()
        canvas.drawPath(outline, outerStrokePaint)
    }

    // ------------------------------------------------------------------ 箭头触摸

    private fun handleArrowTouch(direction: Int, event: MotionEvent): Boolean {
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> startHold(direction)
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> stopHold()
            // 手指在箭头上滑来滑去不改变节奏：节奏只跟按住时长有关，跟着手指走会让
            // 「按住的手指微微一动」变成多出几格。
            else -> return true
        }
        return true
    }

    private fun startHold(direction: Int) {
        cancelHold()
        holding = true
        holdDirection = direction
        holdStartedAt = SystemClock.uptimeMillis()
        holdEmitted = 0
        setArrowActive(direction, true)
        fireNotch(direction)
        holdEmitted = 1
        scheduleNext()
    }

    private fun stopHold() {
        if (!holding) return
        cancelHold()
    }

    private fun cancelHold() {
        holding = false
        handler.removeCallbacks(repeatTick)
        setArrowActive(holdDirection, false)
    }

    /** 箭头按下 / 连续滚动期间的高亮：不然用户点了会觉得「没反应」。 */
    private fun setArrowActive(direction: Int, active: Boolean) {
        val view = arrowViews[direction] ?: return
        if (active) {
            activeArrow = direction
            view.setTextColor(MousePanelPalette.LATCH_INK_ARGB)
        } else {
            if (activeArrow == direction) activeArrow = null
            view.setTextColor(MousePanelPalette.LABEL_ARGB)
        }
        invalidate()
    }

    /**
     * 每一跳问一次「到现在一共该出几格」，只补差额。
     *
     * 不问固定间隔出格：主线程被视频解码/GC 占住时，定时器会跳，补差额保证
     * 「按住 1s = 8 格」在真机上与单测里是同一个数（见 [WheelRepeat.notchesHeld]）。
     */
    private fun pumpHold() {
        if (!holding) return
        val elapsed = SystemClock.uptimeMillis() - holdStartedAt
        val target = WheelRepeat.notchesHeld(elapsed)
        while (holdEmitted < target) {
            fireNotch(holdDirection)
            holdEmitted++
        }
        scheduleNext()
    }

    private fun scheduleNext() {
        if (!holding) return
        handler.removeCallbacks(repeatTick)
        handler.postAtTime(repeatTick, holdStartedAt + WheelRepeat.nextNotchAtMs(holdEmitted))
    }

    private fun fireNotch(direction: Int) {
        onWheelNotch?.invoke(direction)
    }

    override fun onDetachedFromWindow() {
        // 面板被移出窗口时触摸流不会再有 UP：不在这里收尾，箭头会一直保持「按住」的高亮。
        cancelHold()
        super.onDetachedFromWindow()
    }

    // ------------------------------------------------------------------ 小工具

    private val keyRadius: Float get() = dpF(4f)

    private fun rectOf(box: MousePanelLayout.Box): RectF =
        RectF(dpF(box.leftDp), dpF(box.topDp), dpF(box.rightDp), dpF(box.bottomDp))

    private fun frameParams(box: MousePanelLayout.Box): LayoutParams =
        LayoutParams(dpF(box.widthDp).roundToInt(), dpF(box.heightDp).roundToInt()).apply {
            leftMargin = dpF(box.leftDp).roundToInt()
            topMargin = dpF(box.topDp).roundToInt()
        }

    private fun dpF(value: Float): Float = value * density
}
