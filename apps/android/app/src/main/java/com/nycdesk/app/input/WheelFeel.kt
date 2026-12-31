package com.nycdesk.app.input

import kotlin.math.abs

/**
 * 滚轮的**手感换算**：步长、方向、两轴优先。
 *
 * 全部是「纯函数 + 常量」，没有任何状态、时间窗统计或随机数：给定输入永远得到同一个输出，
 * JVM 单测直接把锚点钉死。手感参数（步长、格宽）也集中在这里 ——
 * 它们会被真机反复调，散在调用方里就会「改一个数忘了另一处」。
 *
 * 为什么拖动按**固定 px/格**线性映射（NYCD-491）：旧口径是 40dp/格（560dpi 手机 = 140px/格）
 * 加「越快越细」的速度自适应与抬手惯性，实测 550px 竖拖只滚 3 格，用户反馈「不灵敏」。
 * 远端画面在屏幕上约 1:1 物理像素显示，手指在玻璃上走的 px 与远端内容走的 px 同一量级，
 * 所以步长按**屏幕像素**取 48px/格（触屏滚轮 30–60px/格的中值，约等于 Windows 一格 3 行），
 * 不随 density 缩放（按 dp 算在大屏手机上又回到 140px/格）；格数只由总位移决定，
 * 与拖动快慢无关 —— 快划不会莫名变细，松手即停、不续走惯性。
 */
object WheelFeel {
    /**
     * 一格滚轮的协议增量（Windows 的 WHEEL_DELTA）。
     *
     * **只有这一个来源**：半透明滚轮条（[WheelBarController]）、中缝箭头的「点一下 = 一格」
     * 都走这里。各写一份 120，迟早会有一边改成 40 或 240，
     * 表现为「手指划一格与箭头点一下，远端滚的距离不一样」——用户说不出哪里不对，只会觉得飘。
     */
    const val WHEEL_UNIT: Int = 120

    /**
     * 滚轮方向符号约定：**内容跟着手指走**。
     *
     * 手指向下 = 内容下移 = 正 delta（Windows WHEEL_DELTA 正 = 向上滚，表现是内容下移），
     * 所以「向上滚 = 内容下移」的 ▲ 是**正**号。
     */
    const val NOTCH_UP: Int = +1

    /** ▼：内容上移（向下滚），与 [NOTCH_UP] 相反。 */
    const val NOTCH_DOWN: Int = -1

    /** 滚轮灵敏度默认值与上下限（用户交互稿：0.5–3.0，默认 1.0）。 */
    const val DEFAULT_WHEEL_SENSITIVITY: Float = 1f
    const val MIN_WHEEL_SENSITIVITY: Float = 0.5f
    const val MAX_WHEEL_SENSITIVITY: Float = 3f

    /**
     * 拖动步长（**屏幕像素**）：手指竖直走 48px = 一格（1.0× 灵敏度）。
     *
     * 取 30–60px/格量级的中值：550px 竖拖 ≈ 11 格（旧口径 3 格）；灵敏度滑杆仍乘在位移上，
     * 0.5× → 96px/格，3.0× → 16px/格。按物理像素而不是 dp：远端视频帧按屏幕像素显示，
     * 手指位移与内容位移同量级才能「跟手」。
     */
    const val DRAG_STEP_PX: Float = 48f

    /** 方向 × 格数 → 协议里的 delta（▲ 一格 = +120，▼ 两格 = −240）。 */
    fun notchDelta(direction: Int, notches: Int = 1): Int = direction * notches * WHEEL_UNIT

    /**
     * 两轴「明显大于」的比值：tan(70°) ≈ 2.75。
     *
     * 用户给的交互稿口径是「与主轴偏离 20° 以内算单轴」——距主轴 20° 时两轴位移之比
     * 正好是 tan(70°)，所以这条线与「20° 死区」是同一件事的两种写法。
     * 比原来的 1.5 更严：1.5 只要求偏离 34° 以内，斜着手划就会两轴同发，
     * 而远端 Chrome 会把两轴滚轮都吃下去，表现为画面斜着飘。
     */
    const val AXIS_DOMINANCE_RATIO: Float = 2.75f

    /** 滚轮走哪条轴：单轴优先，真斜滚才两轴都走。 */
    enum class Axis { HORIZONTAL, VERTICAL, BOTH }

    /** 从落手到此刻的两轴总位移里，哪一轴说了算（见 [AXIS_DOMINANCE_RATIO]）。 */
    fun axisOf(dx: Float, dy: Float): Axis = when {
        // 严格大于：零位移（两轴都是 0）要落在 BOTH，否则「还没动」会被判成横向。
        abs(dx) > abs(dy) * AXIS_DOMINANCE_RATIO -> Axis.HORIZONTAL
        abs(dy) > abs(dx) * AXIS_DOMINANCE_RATIO -> Axis.VERTICAL
        else -> Axis.BOTH
    }
}
