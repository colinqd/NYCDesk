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
 * ## 移动量是**相对位移**，不是绝对坐标
 *
 * [onMove] 交出的是「这一步手指走了多少」（移动模式），宿主据此决定是移动远端光标
 * 还是平移本地画面。**绝不交出触点自身的坐标**：那个值语义上是「点到了画面里的哪个位置」，
 * 只能喂给绝对定位的鼠标，而触摸板要的是相对位移。
 *
 * 这两者曾经混用过一次，后果是：手指在采集板上移动 10px，远端光标会跑到「画面 10% 处」；
 * 手指退回来一点，光标还锚在最后那次触点处 —— 表现为**光标不跟手、落点永远偏移**，
 * 而且偏得毫无规律（取决于触点离采集板左边多远），看起来像注入层的问题，实际是单位错了。
 * 一个触摸板手势要能稳定点中 20px 的目标，位移必须按**增益**换算，而不是按比例映射。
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
    /**
     * 移动模式：把单指的位移解释成什么。
     *
     * - [MoveMode.Pointer]：**触摸板**语义，位移 = 鼠标自己要走的距离（宿主按增益换算成远端像素）。
     * - [MoveMode.Pan]：**拖画面**语义，位移 = 视口要移动的方向（触点右移 = 想看更左边的内容）。
     */
    enum class MoveMode {
        Pointer,
        Pan,
    }

    /** 当前移动模式。放大后由宿主切到 [MoveMode.Pan]，复位后切回 [MoveMode.Pointer]。 */
    var moveMode: MoveMode = MoveMode.Pointer

    /**
     * 单指拖动位移（**相对**增量，单位：本 View 像素）。
     *
     * 注意语义：交出去的是「这一步手指走了多少」，**不是**触点坐标。
     * 确认进入拖动的那一帧，交的是「从落点到当前点」的整段位移。
     */
    var onMove: ((dx: Float, dy: Float) -> Unit)? = null

    /**
     * 指尖**位置**（本 View 像素），单指按下期间每帧回调。
     *
     * 与 [onMove] 是两件不同的事，刻意分成两个回调：绝对定位语义要的是「手指落在哪个点」，
     * 相对位移语义要的是「走了多少」。曾经把位置塞进 [onMove]（因为两者都是浮点数），
     * 于是在触摸板语义下按一下等于先让光标飞出手指坐标那么远——「一点就偏」的直接成因。
     *
     * 亚阈值的微动也照常上报：绝对语义下光标必须从第一像素起就跟手，而不是等越过拖动
     * 阈值才瞬移过去。
     */
    var onTrack: ((x: Float, y: Float) -> Unit)? = null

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
        // 手指一落下就把位置交出去：绝对语义下「手指落在哪，光标就该在哪」。
        // 这一步同时保证了随后的 tap / 长按右键落在指尖处（按键帧本身不移动光标）。
        onTrack?.invoke(downX, downY)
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
        // 差分必须用**移动前**的 lastX/lastY 当起点：先写 last 再读就成了 x-x=0，
        // 每一步位移都变成 (0,0)，拖动完全不跟手（这个错曾经真实存在过）。
        val beforeX = lastX
        val beforeY = lastY
        lastX = x
        lastY = y
        when (state) {
            State.Pending -> {
                // 长按已成立（右键按着）：此时手指微动不升级成拖动，否则抬手会走拖动分支、
                // 漏掉 Right up，远端右键就永久粘住了。右键拖拽选择本版不做。
                // 位置也不上报：右键按住时挪光标 = 右键拖拽，Windows 会弹出「移动到此处」菜单。
                if (rightButtonHeld) return
                // 位置先于定性上报：绝对语义下光标从第一像素起就要跟手。
                onTrack?.invoke(x, y)
                if (distanceFromDown(x, y) >= tapSlopPx) {
                    // 越过阈值：定性为拖动，并把「从落点到当前点」这一整段位移补发一次，
                    // 避免第一段位移丢失（否则起步会少走十几像素，手感发钝）。
                    state = State.Dragging
                    emitMove(downX, downY, x, y)
                }
                // 未越过阈值时故意不发相对位移：否则轻点时远端光标会先抖一下。
                // （绝对定位不受影响 —— 那是 onTrack 的事，位置本来就该跟着手指走。）
            }
            State.Dragging -> {
                onTrack?.invoke(x, y)
                emitMove(beforeX, beforeY, x, y)
            }
            // Scrolling 期间剩下一根手指的移动忽略：滚动还没结束，不能顺手挪光标。
            else -> Unit
        }
    }

    /**
     * 把「从 (fromX,fromY) 走到 (x,y)」这一步换算成本模式的位移交出去。
     *
     * 两种模式对同一个手指动作的解释相反，这是刻意的：
     * - [MoveMode.Pointer]：手指往右 → 光标往右，**同向**；
     * - [MoveMode.Pan]：手指往右 → 想看画布**左边**的内容 → 视口左移，**反向**。
     * 反向放在这里而不是让宿主自己乘 -1，是因为拖动确认那一帧补发的是
     * 「落点 → 当前点」，宿主拿不到落点，无法自己算反向量。
     *
     * 注意：这里**只发位移**，不带落点。曾经在拖动确认那一帧之后还顺手发过一次
     * 「落点的绝对坐标」，想着「顺便把光标挪过去」；结果宿主把它当位移的起点用，
     * 位移与位置两套坐标系在同一根手指上打架，光标被钉在指下、越拖越偏。
     * 落点只有 [onButton] 该管（tap / 长按），拖动一律只认位移。
     */
    private fun emitMove(fromX: Float, fromY: Float, x: Float, y: Float) {
        val dx = x - fromX
        val dy = y - fromY
        if (moveMode == MoveMode.Pan) onMove?.invoke(-dx, -dy) else onMove?.invoke(dx, dy)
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
            // tap：落点已由 down() 的 onTrack 定位过，这里只补按键。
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
     * 这里**不再**上报位置：双指落下是缩放/滚动的开始，不是「想把光标挪到这里」。
     * 旧实现在这里发了一次坐标（占的是 [onMove] 的位移位），于是每次双指滚动都会先把
     * 光标按手指坐标飞出去一段 —— 用户看到的是「一碰画面光标乱跳」。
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