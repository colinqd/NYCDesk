package com.nycdesk.app.input

import kotlin.math.abs
import kotlin.math.max
import kotlin.math.min

/**
 * 输入注入的**决策层**：把手势事件合并成一条 gesture、把按键翻译成文字/全局动作。
 *
 * 为什么把决策与 Android API 分开：`dispatchGesture` / `ACTION_SET_TEXT` 只有真机能验证，
 * 而「拖动是不是合并成了一条」「抬手时清没清」「无障碍没开时会不会照样发」这三件事必须
 * 在 JVM 单测里钉住。平台层（[AccessibilityInputSink]）只负责把这里的决定翻译成 API 调用。
 *
 * ## 手势合并（本类的核心约束）
 *
 * `dispatchGesture` 没有「增量路径」：一条 [android.accessibilityservice.GestureDescription]
 * 就是一次完整的按下→移动→抬起。逐帧派发会变成一串**互相独立的**短滑动，手机端表现为
 * 拖动时画面一顿一顿的（每个 move 都是一次新的触摸）。所以这里从 DOWN 到 UP 只攒一条路径：
 *   - 同一帧内到达的多个 move 只取**该帧最后一个位置**（按帧合并，[frameMs]）；
 *   - 路径点数有上限（[maxPoints]，[GestureDescription] 的路径太长会拖慢注入），超了就对半抽稀；
 *   - 抬手时一次性派发，时长 = 实际按住时长（点击 ≈ 几十毫秒，长按 ≥ [longPressMs]）。
 *
 * 已知能力缺口：拖动只在**抬手时**落到设备上，按住期间远端看不到中间位移。这是
 * AccessibilityService 路径的固有限制（docs 的实施方案把它列为「能力受限」），不是这里的实现选择；
 * 要实时拖动只能走 Shizuku/root 那条 `injectInputEvent` 的路。
 *
 * 纯 Kotlin：零 `android.*`，JVM 单测直接驱动。
 */
class InjectionEngine(
    /** 无障碍服务是否可用。每次注入前都问一遍：服务可能刚被系统关掉。 */
    private val ready: () -> Boolean,
    /** 当前显示（当前旋转方向）的像素尺寸。**每次**注入都重新读，不缓存。 */
    private val bounds: () -> ScreenGeometry.Bounds,
    private val output: Output,
    private val nowMs: () -> Long = { System.nanoTime() / 1_000_000L },
    /** 帧长：同一帧内的多个 move 只保留最后一个点。 */
    private val frameMs: Long = 16L,
    /** 点击的最小注入时长：太短的 gesture 有些 ROM 会直接丢掉。 */
    private val tapMs: Long = 40L,
    /** 长按判据（与 Android 默认 ViewConfiguration 同量级；只在报告/测试里用，不参与注入时长）。 */
    private val longPressMs: Long = 500L,
    /** 一条 gesture 最多保留的路径点数。 */
    private val maxPoints: Int = 64,
) {

    /** 平台层的注入出口。所有方法返回 false = 没有落到设备上（调用方不许当成成功）。 */
    interface Output {
        /** 派发一条完整手势。[durationMs] 必须 ≥ 1。 */
        fun stroke(points: List<ScreenGeometry.PointPx>, durationMs: Long): Boolean

        /** 把 [text] 追加到当前焦点输入框（`ACTION_SET_TEXT`）。 */
        fun appendText(text: String): Boolean

        /** 删掉焦点输入框的最后一个字符。 */
        fun deleteBackward(): Boolean

        /** 执行一个全局动作；[action] 取值见 [GlobalAction]。 */
        fun globalAction(action: Int): Boolean

        /** 清掉平台层可能还挂着的状态（未完成手势、缓存的节点）。 */
        fun release()
    }

    /** `AccessibilityService.performGlobalAction` 的取值（照抄 AOSP 常量，避免 import Android）。 */
    object GlobalAction {
        const val BACK = 1
        const val HOME = 2
        const val RECENTS = 3
        const val NOTIFICATIONS = 4
    }

    /** 指针动作：取值与 `net/host/HostInput.ACTION_*` **逐字相同**（0=移动，1=按下，2=抬起）。 */
    object PointerAction {
        const val MOVE = 0
        const val DOWN = 1
        const val UP = 2
    }

    /**
     * 鼠标键：取值与 `net/host/HostInput.BUTTON_*` 相同（0..5，不是 `MotionEvent` 的位掩码）。
     *
     * 无障碍手势只有「触摸」这一种语义，所以这里只能给按键一个有意义的映射：
     * 左键 = 普通点击/拖动，右键 = 长按（Android 的上下文菜单手势），其余键无法表达、返回 false。
     */
    object PointerButton {
        const val NONE = 0
        const val LEFT = 1
        const val RIGHT = 2
        const val MIDDLE = 3
        const val X1 = 4
        const val X2 = 5
    }

    /** 按键动作：取值与 `net/host/HostInput.KEY_*` 相同（0=按下，1=抬起，2=文本）。 */
    object KeyAction {
        const val DOWN = 0
        const val UP = 1
        const val TEXT = 2
    }

    /** 一格滚轮对应的手指位移 = 屏高的这一比例（再小就滚不动列表，再大就会一下滚过头）。 */
    private val wheelTravelRatio = 0.25f

    private val points = ArrayList<ScreenGeometry.PointPx>(maxPoints)
    private val heldKeys = LinkedHashSet<Int>()
    private var pressed = false
    private var downAtMs = 0L
    private var lastSampleAtMs = 0L
    private var latest: ScreenGeometry.PointPx? = null

    /** 当前仍认为按着的键（测试与日志用；[releaseAll] 之后必须为空）。 */
    val held: Set<Int> get() = heldKeys.toSet()

    /** 正在攒的手势里有多少个点（测试用，0 = 没有按下）。 */
    val pendingPoints: Int get() = points.size

    /** 现在有没有一条手势在攒（等价于「手指还按着」）。 */
    val isPressing: Boolean get() = pressed

    fun isReady(): Boolean = ready()

    /** 不可用原因；可用时为 null（InputSink 的口径）。 */
    fun notReadyReason(): String? = if (ready()) null else NOT_READY_REASON

    /**
     * 一个指针事件。[x]/[y] 是归一坐标 0..1（`HostInput` 已把 `x_norm/y_norm` 除以 10000）。
     *
     * 返回 false = 这次事件没有任何东西落到设备上（无障碍没开、没有按下、动作/按键不可表达）。
     * `deltaX`/`deltaY` 只用于兼容协议里的相对位移：触屏注入只认绝对坐标，[onWheel] 另有入口。
     */
    fun onPointer(action: Int, x: Float, y: Float, button: Int = PointerButton.LEFT): Boolean {
        if (!ready()) {
            heldKeys.clear()
            return false
        }
        val size = bounds()
        val now = nowMs()
        return when (action) {
            PointerAction.DOWN -> {
                val point = ScreenGeometry.toPixels(x, y, size.width, size.height)
                if (button == PointerButton.RIGHT) {
                    // 右键在触屏上没有"第二按键"，用 Android 的上下文菜单手势（长按）表达。
                    // 这是一次性的完整手势，不进入拖动状态；随后的 UP 没有东西可落。
                    reset()
                    pressed = false
                    return output.stroke(listOf(point), longPressMs)
                }
                if (button != PointerButton.LEFT && button != PointerButton.NONE) return false
                points.clear()
                points.add(point)
                pressed = true
                downAtMs = now
                lastSampleAtMs = now
                latest = point
                true
            }

            PointerAction.MOVE -> {
                if (!pressed) return false
                latest = ScreenGeometry.toPixels(x, y, size.width, size.height)
                // 同一帧里的其余点只更新「本帧最后位置」，帧边界到了才把它收进路径（按帧合并）。
                if (now - lastSampleAtMs >= frameMs) acceptLatest(now)
                true
            }

            PointerAction.UP -> {
                if (!pressed) return false
                val up = ScreenGeometry.toPixels(x, y, size.width, size.height)
                if (up != points.lastOrNull()) points.add(up)
                pressed = false
                val path = trimmed()
                if (path.isEmpty()) return false
                val elapsed = max(now - downAtMs, tapMs).coerceAtMost(MAX_GESTURE_MS)
                reset()
                output.stroke(path, elapsed)
            }

            else -> false
        }
    }

    /**
     * 滚轮（协议 `wheel`/`hwheel`，120 = 一格）。
     *
     * 无障碍没有「滚轮事件」，只能用一次短滑动表达。方向遵守协议的符号约定：
     * **正值 = 内容向下/向右移动**，所以手指要往**反方向**划（内容跟着手指走）。
     *
     * 两轴同时非零是协议里的非法帧，直接拒收，不猜哪个优先。
     */
    fun onWheel(deltaX: Int, deltaY: Int): Boolean {
        if (!ready()) return false
        val vertical = deltaY != 0
        val horizontal = deltaX != 0
        if (vertical == horizontal) return false
        val size = bounds()
        val center = latest ?: ScreenGeometry.PointPx(size.width / 2f, size.height / 2f)
        val notches = abs(if (vertical) deltaY else deltaX) / WHEEL_NOTCH.toFloat()
        if (notches <= 0f) return false
        val travel = if (vertical) size.height * wheelTravelRatio else size.width * wheelTravelRatio
        // 一格至少 24px：notches 可能是 0.5（半格），太小会被系统当成点击。
        val distance = (notches * travel).coerceAtLeast(MIN_WHEEL_TRAVEL)
        val start: ScreenGeometry.PointPx
        val end: ScreenGeometry.PointPx
        if (vertical) {
            val half = distance / 2f
            val forward = deltaY > 0
            start = ScreenGeometry.PointPx(center.x, if (forward) center.y + half else center.y - half)
            end = ScreenGeometry.PointPx(center.x, if (forward) center.y - half else center.y + half)
        } else {
            val half = distance / 2f
            val forward = deltaX > 0
            start = ScreenGeometry.PointPx(if (forward) center.x + half else center.x - half, center.y)
            end = ScreenGeometry.PointPx(if (forward) center.x - half else center.x + half, center.y)
        }
        val path = listOf(clamp(start, size), clamp(end, size))
        val duration = (WHEEL_MS_PER_NOTCH * notches).toLong().coerceIn(WHEEL_MIN_MS, WHEEL_MAX_MS)
        return output.stroke(path, duration)
    }

    /**
     * 一次按键。`text != null` 表示「这一条是文���」，用 `ACTION_SET_TEXT` 直接落字；
     * 否则按扫描码翻译成 Android 能表达的动作（[ScanCodes] 的键位口径）。
     *
     * 为什么只有这几类键：无障碍没有「向任意应用发按键」的通道。能表达的是**文字**、
     * `ACTION_SET_TEXT` 与有限的全局动作；方向键/功能键在这里会返回 false，绝不假装注入过。
     */
    fun onKey(action: Int, keysym: Int, text: String?): Boolean {
        if (!ready()) {
            heldKeys.clear()
            return false
        }
        if (!text.isNullOrEmpty()) {
            // KEY_TEXT 是一次整段投递（没有 down/up 配对），落一次就够。
            return output.appendText(text)
        }
        val down = action == KeyAction.DOWN
        return when {
            !down -> {
                heldKeys.remove(keysym)
                true
            }

            keysym == ScanCodes.ESCAPE -> {
                heldKeys.add(keysym)
                output.globalAction(GlobalAction.BACK)
            }

            keysym == ScanCodes.ENTER || keysym == ScanCodes.NUMPAD_ENTER -> {
                heldKeys.add(keysym)
                output.appendText("\n")
            }

            keysym == ScanCodes.BACKSPACE -> {
                heldKeys.add(keysym)
                output.deleteBackward()
            }

            keysym == ScanCodes.TAB -> {
                heldKeys.add(keysym)
                output.appendText("\t")
            }

            else -> {
                heldKeys.add(keysym)
                false
            }
        }
    }

    /**
     * 断开时必须调用：清掉按住的键、未完成的手势与平台层缓存。
     *
     * 为什么手势直接丢弃而不是补一个抬起：DOWN 到 UP 之间**一个字节都还没发出去**
     * （见类注释的合并策略），所以设备上本来就没有这条触摸，补抬起只会制造一次幽灵点击。
     */
    fun releaseAll() {
        pressed = false
        points.clear()
        latest = null
        heldKeys.clear()
        output.release()
    }

    private fun acceptLatest(now: Long) {
        val point = latest ?: return
        if (point != points.lastOrNull()) points.add(point)
        lastSampleAtMs = now
    }

    /** 抽稀到 [maxPoints] 以内，首尾必须保留（首 = 按下点，尾 = 抬起点）。 */
    private fun trimmed(): List<ScreenGeometry.PointPx> {
        if (points.size <= maxPoints) return points.toList()
        val out = ArrayList<ScreenGeometry.PointPx>(maxPoints)
        val step = (points.size - 1).toFloat() / (maxPoints - 1)
        for (index in 0 until maxPoints) out.add(points[(index * step).toInt().coerceIn(0, points.size - 1)])
        return out
    }

    private fun reset() {
        points.clear()
        latest = null
        lastSampleAtMs = 0L
    }

    private fun clamp(point: ScreenGeometry.PointPx, size: ScreenGeometry.Bounds): ScreenGeometry.PointPx =
        ScreenGeometry.PointPx(
            point.x.coerceIn(0f, (size.width - 1).coerceAtLeast(0).toFloat()),
            point.y.coerceIn(0f, (size.height - 1).coerceAtLeast(0).toFloat()),
        )

    companion object {
        /** 滚轮一格：协议 `wheel`/`hwheel` 是 120 的倍数。 */
        const val WHEEL_NOTCH = 120

        /** 直接显示给用户的一句话（InputSink.notReadyReason 的口径）。 */
        const val NOT_READY_REASON = "无障碍服务未开启，去设置里打开 NYCDesk 输入"

        /** [android.accessibilityservice.GestureDescription.getMaxGestureDuration] 是 60s。 */
        const val MAX_GESTURE_MS = 60_000L

        private const val MIN_WHEEL_TRAVEL = 24f
        private const val WHEEL_MS_PER_NOTCH = 60f
        private const val WHEEL_MIN_MS = 60L
        private const val WHEEL_MAX_MS = 400L
    }
}
