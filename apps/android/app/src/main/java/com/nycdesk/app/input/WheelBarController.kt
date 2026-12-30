package com.nycdesk.app.input

import kotlin.math.abs
import kotlin.math.hypot

/**
 * 半透明滚轮条的手势状态机（纯 Kotlin，零 android.* 依赖，可 JVM 单测）。
 *
 * 语义只有两条（用户 2026-12-30 拍板「滚轮完全靠可拖动的半透明滚轮条或者按钮」）：
 *   * **在条上竖直拖动 = 相对滚轮**：手指往上拖 = 页面向下滚（负 delta），拖多少滚多少；
 *     步长沿用 [WheelFeel] 的 40dp/格 + 速度自适应（快划变细），抬手按末速度续走惯性。
 *   * **轻点条上半 / 下半 = 上滚 / 下滚一格**：离散步进，位移在 [tapSlopPx] 内才算轻点。
 *
 * 方向与旧手势滚轮同一口径：`+dy → +delta`（手指向下 = 内容下移 = Windows 正 WHEEL_DELTA）。
 * 灵敏度乘在位移上（等价于 `WheelDelta = TouchDelta × Sensitivity`），与旧判定器一致。
 *
 * 时间戳由调用方给（`MotionEvent.eventTime`）；不提供时间时按慢速处理、不发惯性 ——
 * 不猜时间，也让单测可以逐帧钉住手感。
 */
class WheelBarController(
    /** 条的高度（像素）：轻点上半/下半的判据（`downY < barHeightPx / 2`）。 */
    var barHeightPx: Float = 0f,
    /** 慢速步长（像素）：生产路径是 40dp × density。 */
    private val wheelStepPx: Float = WheelFeel.SLOW_STEP_DP,
    /** 一格滚轮的协议增量（Windows WHEEL_DELTA）。 */
    private val wheelUnit: Int = WheelFeel.WHEEL_UNIT,
    /** 轻点与拖动的位移分界（像素）：生产路径是 12dp × density。 */
    private val tapSlopPx: Float = DEFAULT_TAP_SLOP_DP,
    sensitivity: Float = WheelFeel.DEFAULT_WHEEL_SENSITIVITY,
) {
    /** 滚轮输出：delta 为 [wheelUnit] 的整数倍，正值 = 向上滚（内容下移）。 */
    var onWheel: ((delta: Int) -> Unit)? = null

    /** 滚轮灵敏度（0.5–3.0，1.0 = 原始手感）；非法值落到范围内，绝不保留 NaN。 */
    var wheelSensitivity: Float = WheelFeel.DEFAULT_WHEEL_SENSITIVITY
        set(value) {
            field = if (value.isNaN()) {
                WheelFeel.DEFAULT_WHEEL_SENSITIVITY
            } else {
                value.coerceIn(WheelFeel.MIN_WHEEL_SENSITIVITY, WheelFeel.MAX_WHEEL_SENSITIVITY)
            }
        }

    init {
        wheelSensitivity = sensitivity
    }

    private var active = false
    private var downX = 0f
    private var downY = 0f
    private var lastY = 0f
    private var moved = false
    private var accumPx = 0f
    private var lastMoveTimeMs = NO_TIME
    private var velocityPxPerSec = 0f

    private var inertiaStartMs = NO_TIME
    private var inertiaSpeedDpPerSec = 0f
    private var inertiaSign = 1
    private var inertiaEmitted = 0

    /** 惯性是否还在走（视图据此决定要不要继续按帧驱动 [advanceInertia]）。 */
    val isInertiaActive: Boolean get() = inertiaStartMs != NO_TIME

    /** 手指按下：掐掉上一段惯性，起一次新的判定。 */
    fun down(x: Float, y: Float, timeMs: Long = NO_TIME) {
        stopInertia()
        active = true
        downX = x
        downY = y
        lastY = y
        moved = false
        accumPx = 0f
        velocityPxPerSec = 0f
        lastMoveTimeMs = timeMs
    }

    /** 手指移动：累积相对位移并换算格数；越过 slop 之后才真正出格（轻点不先抖出一格）。 */
    fun move(x: Float, y: Float, timeMs: Long = NO_TIME) {
        if (!active) return
        if (hypot(x - downX, y - downY) >= tapSlopPx) moved = true
        val dy = (y - lastY) * wheelSensitivity
        lastY = y
        val dtMs = if (timeMs == NO_TIME || lastMoveTimeMs == NO_TIME) {
            0L
        } else {
            (timeMs - lastMoveTimeMs).coerceAtLeast(0L)
        }
        if (timeMs != NO_TIME) lastMoveTimeMs = timeMs
        if (dtMs > 0L) velocityPxPerSec = dy * 1000f / dtMs
        emitBy(dy, dtMs)
    }

    /** 手指抬起：未越过 slop = 轻点（上/下半各一格），否则按末速度决定是否续走惯性。 */
    fun up(x: Float, y: Float, timeMs: Long = NO_TIME) {
        if (!active) return
        active = false
        if (hypot(x - downX, y - downY) >= tapSlopPx) moved = true
        if (!moved) {
            val direction = if (downY < barHeightPx / 2f) WheelFeel.NOTCH_UP else WheelFeel.NOTCH_DOWN
            onWheel?.invoke(WheelFeel.notchDelta(direction))
            return
        }
        startInertia(timeMs)
    }

    /** 手势取消（ACTION_CANCEL / 隐藏 / 分离）：作废当前手势并停掉惯性。 */
    fun cancel() {
        active = false
        stopInertia()
    }

    private fun emitBy(dy: Float, dtMs: Long) {
        accumPx += dy
        if (!moved) return
        val speedPxPerSec = if (dtMs > 0L) abs(dy) * 1000f / dtMs else 0f
        val step = wheelStepPx * WheelFeel.stepMultiplier(speedPxPerSec, wheelStepPx)
        if (step <= 0f) return
        val notches = (accumPx / step).toInt()
        if (notches != 0) {
            accumPx -= notches * step
            onWheel?.invoke(notches * wheelUnit)
        }
    }

    private fun startInertia(timeMs: Long) {
        if (timeMs == NO_TIME) return
        val pxPerDp = wheelStepPx / WheelFeel.SLOW_STEP_DP
        if (pxPerDp <= 0f) return
        val speedDpPerSec = abs(velocityPxPerSec) / pxPerDp
        if (speedDpPerSec < WheelFeel.INERTIA_MIN_SPEED_DP_PER_SEC) return
        if (velocityPxPerSec == 0f) return
        inertiaSign = if (velocityPxPerSec > 0f) 1 else -1
        inertiaSpeedDpPerSec = speedDpPerSec
        inertiaStartMs = timeMs
        inertiaEmitted = 0
    }

    /**
     * 推进惯性：把「从甩出到 [timeMs]」应发的累计格数补发出去，返回是否还要继续驱动。
     *
     * 与旧判定器同一口径：累计值而不是本拍增量，宿主以任何节奏轮询都不会多发；
     * 600ms 或 10 格封顶后自己停住。
     */
    fun advanceInertia(timeMs: Long): Boolean {
        val startMs = inertiaStartMs
        if (startMs == NO_TIME || timeMs == NO_TIME) return false
        val elapsed = timeMs - startMs
        val target = WheelFeel.inertiaNotches(inertiaSpeedDpPerSec, elapsed)
        val pending = target - inertiaEmitted
        if (pending > 0) {
            inertiaEmitted = target
            onWheel?.invoke(pending * wheelUnit * inertiaSign)
        }
        val done = elapsed >= WheelFeel.INERTIA_MAX_DURATION_MS ||
            target >= WheelFeel.INERTIA_MAX_NOTCHES
        if (done) stopInertia()
        return !done
    }

    /** 取消惯性（再次触摸、手势取消、控件隐藏/分离时）。 */
    fun stopInertia() {
        inertiaStartMs = NO_TIME
        inertiaSpeedDpPerSec = 0f
        inertiaEmitted = 0
    }

    companion object {
        /** 轻点与拖动的位移分界：沿用单指手势的 12dp，不另造阈值。 */
        const val DEFAULT_TAP_SLOP_DP: Float = TouchGestureTracker.DEFAULT_TAP_SLOP_DP

        /** 调用方不提供时间戳时的哨兵值（不猜时间、不发惯性）。 */
        private const val NO_TIME: Long = Long.MIN_VALUE
    }
}
