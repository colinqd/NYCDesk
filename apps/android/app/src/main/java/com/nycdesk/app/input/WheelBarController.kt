package com.nycdesk.app.input

import kotlin.math.hypot

/**
 * 半透明滚轮条的手势状态机（纯 Kotlin，零 android.* 依赖，可 JVM 单测）。
 *
 * 语义只有两条（用户 2026-12-30 拍板「滚轮完全靠可拖动的半透明滚轮条或者按钮」）：
 *   * **在条上竖直拖动 = 相对滚轮**：手指往上拖 = 页面向下滚（负 delta），拖多少滚多少；
 *     线性映射：竖直位移每满 [WheelFeel.DRAG_STEP_PX] px（1.0× 灵敏度）出 1 格，
 *     格数只由总位移决定，与拖动快慢无关；抬手只丢弃不足一格的余量，不续走惯性。
 *   * **轻点条上半 / 下半 = 上滚 / 下滚一格**：离散步进，位移在 [tapSlopPx] 内才算轻点。
 *
 * 方向与旧手势滚轮同一口径：`+dy → +delta`（手指向下 = 内容下移 = Windows 正 WHEEL_DELTA）。
 * 灵敏度乘在位移上（等价于每格步长 = DRAG_STEP_PX / sensitivity），与旧判定器一致。
 */
class WheelBarController(
    /** 条的高度（像素）：轻点上半/下半的判据（`downY < barHeightPx / 2`）。 */
    var barHeightPx: Float = 0f,
    /** 拖动步长（屏幕像素）：手指走满这么多 px 出一格。 */
    private val wheelStepPx: Float = WheelFeel.DRAG_STEP_PX,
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

    /** 手指按下：起一次新的判定。 */
    fun down(x: Float, y: Float) {
        active = true
        downX = x
        downY = y
        lastY = y
        moved = false
        accumPx = 0f
    }

    /** 手指移动：累积相对位移并换算格数；越过 slop 之后才真正出格（轻点不先抖出一格）。 */
    fun move(x: Float, y: Float) {
        if (!active) return
        if (hypot(x - downX, y - downY) >= tapSlopPx) moved = true
        accumPx += (y - lastY) * wheelSensitivity
        lastY = y
        emitAccum()
    }

    /** 手指抬起：把最后一小段位移（末次 MOVE → UP）也计入；未越过 slop = 轻点（上/下半各一格）。 */
    fun up(x: Float, y: Float) {
        if (!active) return
        active = false
        accumPx += (y - lastY) * wheelSensitivity
        lastY = y
        if (hypot(x - downX, y - downY) >= tapSlopPx) moved = true
        if (!moved) {
            val direction = if (downY < barHeightPx / 2f) WheelFeel.NOTCH_UP else WheelFeel.NOTCH_DOWN
            onWheel?.invoke(WheelFeel.notchDelta(direction))
            return
        }
        emitAccum()
    }

    private fun emitAccum() {
        if (!moved || wheelStepPx <= 0f) return
        val notches = (accumPx / wheelStepPx).toInt()
        if (notches != 0) {
            accumPx -= notches * wheelStepPx
            onWheel?.invoke(notches * wheelUnit)
        }
    }

    /** 手势取消（ACTION_CANCEL / 隐藏 / 分离）：作废当前手势。 */
    fun cancel() {
        active = false
    }

    companion object {
        /** 轻点与拖动的位移分界：沿用单指手势的 12dp，不另造阈值。 */
        const val DEFAULT_TAP_SLOP_DP: Float = TouchGestureTracker.DEFAULT_TAP_SLOP_DP
    }
}
