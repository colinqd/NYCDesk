package com.nycdesk.app.input

import kotlin.math.abs
import kotlin.math.hypot

/**
 * 触摸手势 → 鼠标语义的纯 Kotlin 判定器。
 *
 * 为什么单独抽出来：手势判定（tap / 长按 / 拖动 / 双指滚动）是纯状态机 + 阈值比较，
 * 摆进 `View.onTouchEvent` 就只能靠真机手点来验证。这里保持**零 android.\* 依赖**，
 * 输入是「像素坐标 + 事件时间戳 + 当前手指数」，输出是语义回调，JVM 单测可直接逐帧驱动。
 *
 * 平面约定：所有坐标都是**本 View 内的像素**，阈值也按像素传入（调用方用 density 把 dp 换算好），
 * 归一化到 0..10000 由上层做——本类不关心协议口径。
 *
 * 手势语义（与桌面鼠标对齐）：
 *   - tap      —— 按下后 [tapTimeoutMs] 内抬起且位移 < [tapSlopPx] → 左键 down+up（点一下）
 *   - 长按     —— 按下静止超过 [tapTimeoutMs] → 右键 down（抬手时补 up），即右键菜单
 *   - 拖动     —— 位移超过 [tapSlopPx] → 持续 Move，**不**带任何按键
 *   - 双指滑动 —— 手指数 ≥ 2 且中点位移先越过阈值 → 按竖直位移累积换算滚轮，**不**发 Move
 *   - 双指捏合 —— 手指数 ≥ 2 且两指间距先越过阈值 → [onZoom]，**不**发滚轮
 *
 * 双指手势的优先级（旧清单 T3 的约束：两者不能互相抢占）：
 *   第二根手指落下后先进 [State.TwoFingerPending]，**第一次越过阈值的那一方定性，之后锁死**到
 *   全部手指抬起。两者同时越过阈值时按捏合处理——判错的代价不对称：误判成滚轮会让远端页面
 *   翻动（用户得自己滚回来），误判成缩放只是本端画面换了个倍数，捏回去就恢复。
 *
 * 关键纪律：同一根手指按下后，**只允许产生一个语义结果**（左键点击 / 右键 / 拖动 三选一），
 * 用 [state] 单向推进保证「长按触发后抬手不会再补一次左键」。
 */
class TouchGestureTracker(
    /** tap 与长按的分界时间；两者取同一个值，短于它=点击，达到它=长按。 */
    private val tapTimeoutMs: Long = DEFAULT_TAP_TIMEOUT_MS,
    /** 判定是否为「原地按压」的位移阈值（像素）。 */
    /**
     * 位移阈值（像素）。
     *
     * 默认值直接取 dp 常量，只在 density≈1.0 时等于真实像素；
     * **View 必须显式把 dp 乘 density 后传进来**（见 InputPadView），别依赖这个默认。
     */
    private val tapSlopPx: Float = DEFAULT_TAP_SLOP_DP,
    /** 双指每滑动多少像素兑换一格滚轮；同上，View 会传 dp×density。 */
    private val wheelStepPx: Float = DEFAULT_WHEEL_STEP_DP,
    /** 一格滚轮的协议增量（Windows WHEEL_DELTA）。 */
    private val wheelUnit: Int = DEFAULT_WHEEL_UNIT,
    /** 两指间距变化多少像素才算「捏合」；同上，View 会传 dp×density。 */
    private val pinchSlopPx: Float = DEFAULT_PINCH_SLOP_DP,
) {
    /** 单指拖动位移（像素）。只在确认进入拖动后才会回调。 */
    var onMove: ((x: Float, y: Float) -> Unit)? = null

    /** 鼠标按键（button 取协议 MouseButton 口径："Left"/"Right"）。 */
    var onButton: ((button: String, x: Float, y: Float, down: Boolean) -> Unit)? = null

    /** 滚轮：delta 为 [wheelUnit] 的整数倍，正值 = 向上滚（内容下移）。 */
    var onWheel: ((delta: Int, x: Float, y: Float) -> Unit)? = null

    /** 本地缩放：factor 是相对上一次的倍数，锚点为双指中点 (x, y)（本 View 像素）。 */
    var onZoom: ((x: Float, y: Float, factor: Float) -> Unit)? = null

    /** 手势被取消等「需要全释放」的场合回调（对应协议 ReleaseAll）。 */
    var onRelease: (() -> Unit)? = null

    private enum class State {
        /** 无手指。 */
        Idle,
        /** 单指按下，尚未定性（可能变 tap / 长按 / 拖动）。 */
        Pending,
        /** 已确认拖动：后续 Move 全部转发。 */
        Dragging,
        /** 双指已落下，尚未定性（缩放还是滚轮）。 */
        TwoFingerPending,
        /** 已确认双指滚动：后续竖直位移换算滚轮，不再发 Move。 */
        Scrolling,
        /** 已确认捏合缩放：后续间距变化换算缩放，不再发滚轮。 */
        Zooming,
    }

    private var state = State.Idle
    private var downX = 0f
    private var downY = 0f
    private var downTimeMs = 0L
    private var lastX = 0f
    private var lastY = 0f

    /** 长按定时器已经替我们发了右键 down，抬手时要补 up。 */
    private var rightButtonHeld = false

    /** 双指竖向位移累积（像素，>0 表示手指向下）。 */
    private var wheelAccumPx = 0f

    /** 双指落下时的中点与间距，用于判定「捏合」还是「平移」。 */
    private var twoFingerX = 0f
    private var twoFingerY = 0f
    private var span0 = NO_SPAN

    /** 上一次上报给 [onZoom] 时的两指间距，用于算增量倍数。 */
    private var lastSpan = NO_SPAN

    /** 当前是否处于「按住某键」状态，供上层做视觉提示。 */
    val isButtonHeld: Boolean get() = rightButtonHeld

    /**
     * 手指按下。pointers 为本次事件后的手指数（含新按下的这根）。
     *
     * @param x/y  单指时就是该手指位置；双指时传**两指中点**（见 InputPadView 的换算）。
     * @param span 双指间距（像素）。默认 [NO_SPAN] 表示调用方不提供——此时无法判定捏合，
     *             第二根手指落下即进滚动（只有不喂 span 的调用方会走到；生产路径始终提供）。
     */
    fun down(x: Float, y: Float, timeMs: Long, pointers: Int = 1, span: Float = NO_SPAN) {
        if (pointers >= 2) {
            // 第二根手指落下：立刻作废单指阶段的意图像（未发的 tap/长按都不再补发）。
            enterTwoFinger(x, y, span)
            return
        }
        state = State.Pending
        downX = x.coerceAtLeast(0f)
        downY = y.coerceAtLeast(0f)
        downTimeMs = timeMs
        lastX = downX
        lastY = downY
        rightButtonHeld = false
        wheelAccumPx = 0f
        span0 = NO_SPAN
        lastSpan = NO_SPAN
    }

    /**
     * 手指移动。pointers 为当前手指数；双指时 x/y 为两指中点、span 为两指间距。
     */
    fun move(x: Float, y: Float, pointers: Int = 1, span: Float = NO_SPAN) {
        if (pointers >= 2) {
            when (state) {
                State.Scrolling -> {
                    lastX = x
                    // 注意：这里不能先写 lastY，accumulateWheel 要靠「上一次的 lastY」算本次增量。
                    accumulateWheel(y)
                }
                State.Zooming -> zoomStep(x, y, span)
                State.TwoFingerPending -> decideTwoFinger(x, y, span)
                // 单指拖到一半又落下一根手指：放弃拖动语义，转成双指（拖动不带按键，无需收尾）。
                else -> enterTwoFinger(x, y, span)
            }
            return
        }
        lastX = x
        lastY = y
        when (state) {
            State.Pending -> {
                // 长按已成立（右键按着）：此时手指微动不升级成拖动，否则抬手会走拖动分支、
                // 漏掉 Right up，远端右键就永久粘住了。右键拖拽选择本版不做。
                if (rightButtonHeld) return
                if (distanceFromDown(x, y) >= tapSlopPx) {
                    // 越过阈值：定性为拖动，并且把「落点」也补发一次，避免第一段位移丢失。
                    state = State.Dragging
                    onMove?.invoke(x, y)
                }
                // 未越过阈值时故意不发 Move：否则轻点时远端光标会先抖一下。
            }
            State.Dragging -> onMove?.invoke(x, y)
            // Scrolling 期间剩下一根手指的移动忽略：滚动还没结束，不能顺手挪光标。
            else -> Unit
        }
    }

    /** 手指抬起。pointers 为本次事件后仍留在屏上的手指数。 */
    fun up(x: Float, y: Float, timeMs: Long, pointers: Int = 0) {
        if (state == State.Scrolling || state == State.Zooming) {
            if (pointers == 0) {
                state = State.Idle
                wheelAccumPx = 0f
            }
            return
        }
        if (state == State.TwoFingerPending) {
            // 还没定性就抬手：这条手势一个包都没发过，直接作废。
            if (pointers == 0) state = State.Idle
            return
        }
        if (state == State.Dragging) {
            // 拖动结束：不补按键，也不发 ReleaseAll（本来就没按下任何键）。
            state = State.Idle
            return
        }
        if (state != State.Pending) return

        if (rightButtonHeld) {
            // 长按已发右键 down，这里只补 up，绝不回头再补一次左键。
            onButton?.invoke(BUTTON_RIGHT, downX, downY, false)
            rightButtonHeld = false
            state = State.Idle
            return
        }

        val stillWithinSlop = distanceFromDown(x, y) < tapSlopPx
        val elapsed = timeMs - downTimeMs
        if (stillWithinSlop && elapsed < tapTimeoutMs) {
            // tap：先把光标挪到落点再按下，避免在「上一次的旧位置」上触发点击。
            onMove?.invoke(downX, downY)
            onButton?.invoke(BUTTON_LEFT, downX, downY, true)
            onButton?.invoke(BUTTON_LEFT, downX, downY, false)
        }
        // 原地按了很久却没走长按定时器（宿主没调 tick）：按长按语义兜底成右键，
        // 宁可多一次右键也不要「按了半天什么都没发生」。
        else if (stillWithinSlop) {
            onButton?.invoke(BUTTON_RIGHT, downX, downY, true)
            onButton?.invoke(BUTTON_RIGHT, downX, downY, false)
        }
        state = State.Idle
    }

    /**
     * 长按定时器：由 View 用 postDelayed 在 [tapTimeoutMs] 后调用一次。
     *
     * 只在「仍停在 Pending 且没挪动」时生效——此时发右键 down，等抬手再补 up。
     * 返回 true 表示本次真的触发了右键（测试与 UI 提示都靠它判断）。
     */
    fun longPressFired(): Boolean {
        if (state != State.Pending) return false
        // 已经按着右键了：重复触发会再发一次 down，远端按键状态会粘住。
        if (rightButtonHeld) return false
        if (distanceFromDown(lastX, lastY) >= tapSlopPx) return false
        rightButtonHeld = true
        onButton?.invoke(BUTTON_RIGHT, downX, downY, true)
        return true
    }

    /**
     * 手势被取消（ACTION_CANCEL / 被父容器抢走 / 窗口失焦）。
     *
     * 取消的语义是「把可能按住的东西放掉」，所以：自己按下过右键就补 up；
     * 若整条手势还没定性（Pending），说明没有任何按键被按下，无需 ReleaseAll。
     * 只有真正按着键时才发 onRelease，避免把远端「用户自己按住的键」一并撤掉。
     */
    fun cancel() {
        val hadRightDown = rightButtonHeld
        if (hadRightDown) {
            onButton?.invoke(BUTTON_RIGHT, downX, downY, false)
        }
        rightButtonHeld = false
        state = State.Idle
        wheelAccumPx = 0f
        span0 = NO_SPAN
        lastSpan = NO_SPAN
        if (hadRightDown) onRelease?.invoke()
    }

    /**
     * 进入双指手势（未定性）。
     *
     * 中点先喂一次 Move：用户把手指落在哪，光标就挪到哪，后续滚轮才作用在他看的区域上。
     * 这一下是既有行为（滚动前定位），改到定性之后发会让「双指一碰就滚动」的路径失去落点。
     */
    private fun enterTwoFinger(x: Float, y: Float, span: Float) {
        // 兜底：如果单指阶段已经把右键按下（长按成立后又落下第二根手指），
        // 转双指前必须先补 Right up，否则右键会一直粘在远端。
        if (rightButtonHeld) {
            onButton?.invoke(BUTTON_RIGHT, downX, downY, false)
            rightButtonHeld = false
        }
        twoFingerX = x
        twoFingerY = y
        span0 = span
        lastSpan = span
        // 不提供 span 的调用方无法判定捏合，直接进滚动（与改造前口径一致）。
        state = if (span >= 0f) State.TwoFingerPending else State.Scrolling
        wheelAccumPx = 0f
        lastX = x
        lastY = y
        onMove?.invoke(x, y)
    }

    /**
     * 双指手势定性：间距变化 vs 中点位移，谁先越过阈值谁说了算，定性后锁死到抬手。
     *
     * 平移阈值沿用单指拖动阈值（[tapSlopPx]，12dp）：两处都是「手抖不算意图」的同一判据。
     */
    private fun decideTwoFinger(x: Float, y: Float, span: Float) {
        val spanDelta = if (span >= 0f && span0 >= 0f) abs(span - span0) else 0f
        val moveDelta = hypot(x - twoFingerX, y - twoFingerY)
        when {
            // 捏合优先（同阈值时）：见类注释里的「代价不对称」。
            spanDelta >= pinchSlopPx && spanDelta >= moveDelta -> startZooming(x, y, span)
            moveDelta >= tapSlopPx -> startScrolling(x, y)
            else -> Unit
        }
    }

    /** 进入滚动：从这里开始累积滚轮，中点已在此前定位过，不再补发 Move。 */
    private fun startScrolling(x: Float, y: Float) {
        state = State.Scrolling
        wheelAccumPx = 0f
        lastX = x
        lastY = y
    }

    private fun startZooming(x: Float, y: Float, span: Float) {
        state = State.Zooming
        lastSpan = span
        lastX = x
        lastY = y
        // 把「越过阈值之前」已经发生的间距变化一次性补上：否则画面会在定性那一刻跳一下。
        if (span0 > 0f && span > 0f) onZoom?.invoke(x, y, span / span0)
    }

    /** 捏合过程中的增量倍数；锚点取当前中点，手指移动时缩放中心跟着走。 */
    private fun zoomStep(x: Float, y: Float, span: Float) {
        if (span > 0f && lastSpan > 0f && span != lastSpan) {
            onZoom?.invoke(x, y, span / lastSpan)
            lastSpan = span
        }
        lastX = x
        lastY = y
    }

    /**
     * 双指竖向累积换算滚轮。
     *
     * 方向：手指向下滑 = 内容跟着往下走 = 视口上移 = Windows 的**正** WHEEL_DELTA。
     * 依据 host 侧 `input_win.cpp:207` 直接把协议 wheel 塞进 `MOUSEEVENTF_WHEEL` 的 mouseData，
     * 而 Win32 约定正 delta = 向上滚（内容下移）。所以这里 `+位移 → +delta`。
     */
    private fun accumulateWheel(y: Float) {
        val dy = y - lastY
        lastY = y
        wheelAccumPx += dy
        val step = wheelStepPx
        if (step <= 0f) return
        val notches = (wheelAccumPx / step).toInt() // 向零截断：不足一格时不动
        if (notches == 0) return
        wheelAccumPx -= notches * step
        onWheel?.invoke(notches * wheelUnit, lastX, lastY)
    }

    private fun distanceFromDown(x: Float, y: Float): Float = hypot(x - downX, y - downY)

    companion object {
        /** 500ms：与 Android 默认长按阈值（ViewConfiguration.getLongPressTimeout）一致。 */
        const val DEFAULT_TAP_TIMEOUT_MS: Long = 500L

        /** 12dp：小于系统 touchSlop 的常见值（8dp）之上留一点余量，避免手抖被误判成拖动。 */
        const val DEFAULT_TAP_SLOP_DP: Float = 12f

        /** 40dp：一次明显滑动约一格滚轮，手感接近触控板双指滚动。 */
        const val DEFAULT_WHEEL_STEP_DP: Float = 40f

        /**
         * 24dp：双指滚动时两指间距天然有抖动（两根手指不可能完全同步），
         * 取 12dp 会把滚动误判成缩放；24dp 约等于一次明确的捏合动作。
         */
        const val DEFAULT_PINCH_SLOP_DP: Float = 24f

        /** 调用方不提供两指间距时的哨兵值（此时无法判定捏合）。 */
        const val NO_SPAN: Float = -1f

        /** Windows 一格滚轮 = 120。 */
        const val DEFAULT_WHEEL_UNIT: Int = 120

        const val BUTTON_LEFT: String = "Left"
        const val BUTTON_RIGHT: String = "Right"
    }
}