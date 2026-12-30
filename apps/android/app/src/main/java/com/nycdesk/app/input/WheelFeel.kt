package com.nycdesk.app.input

import kotlin.math.abs
import kotlin.math.exp
import kotlin.math.floor

/**
 * 滚轮的**手感换算**：速度 → 步长、甩动 → 惯性格数、两轴 → 单轴优先。
 *
 * 全部是「纯函数 + 常量」，没有任何状态、时间窗统计或随机数：给定输入永远得到同一个输出，
 * JVM 单测直接把锚点钉死。手感参数（阈值、时间常数、格数上限）也集中在这里 ——
 * 它们会被真机反复调，散在调用方里就会「改一个数忘了另一处」。
 *
 * 为什么按**速度**改步长：40dp 一格的固定口径下，慢速微调时一屏要划很久（手指得走出画面），
 * 快速划一屏时又只滚两格（手指几乎要划出屏幕才翻一页）。真实触控板的做法是「慢则细、快则粗」：
 * 速度翻一倍，每格对应的位移减半，用户既有微调精度、也能一甩一屏。
 *
 * 为什么不按「单位时间内的位移统计」决定倍率：那会把倍率变成一个带窗口的状态量，
 * 抬手前那几帧的抖动就能让同一段动作时而两格时而五格，且没法在单测里钉住。
 */
object WheelFeel {
    /**
     * 一格滚轮的协议增量（Windows 的 WHEEL_DELTA）。
     *
     * **只有这一个来源**：半透明滚轮条（[WheelBarController]）、中缝箭头的「点一下 = 一格」
     * 与惯性出格都走这里。各写一份 120，迟早会有一边改成 40 或 240，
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

    /** 方向 × 格数 → 协议里的 delta（▲ 一格 = +120，▼ 两格 = −240）。 */
    fun notchDelta(direction: Int, notches: Int = 1): Int = direction * notches * WHEEL_UNIT

    /** 慢速端步长：40dp 一格（改造前的唯一口径），速度 ≤ [SLOW_SPEED_DP_PER_SEC] 时沿用它。 */
    const val SLOW_STEP_DP: Float = 40f

    /** 快速端上限：一格不再细于 10dp，否则一屏要几千格、远端页面会「飞」过去。 */
    const val FAST_STEP_DP: Float = 10f

    /**
     * 慢速/快速的分界速度（dp/s）：≤ 它按 [SLOW_STEP_DP] 走（微调），往上开始细化。
     *
     * 400dp/s 大约是「手指每秒走 4 格」的节奏 —— 真机上这就是「慢慢挪」与「正常划」的分界。
     */
    const val SLOW_SPEED_DP_PER_SEC: Float = 400f

    /**
     * 惯性起效门槛（dp/s）：低于它抬手就停（轻轻放手指不该继续滚）。
     *
     * 取与 [SLOW_SPEED_DP_PER_SEC] 同一个量级：慢速挪完抬手，内容应当立刻停在原处。
     */
    const val INERTIA_MIN_SPEED_DP_PER_SEC: Float = 400f

    /** 惯性衰减时间常数（ms）：速度按 e^(-t/τ) 衰减，350ms 时还剩 37%。 */
    const val INERTIA_TAU_MS: Float = 350f

    /** 惯性总时长上限（ms）：600ms 之后一律不再发格，否则像「自己在那儿滚」。 */
    const val INERTIA_MAX_DURATION_MS: Long = 600L

    /**
     * 惯性总格数上限：10 格 ≈ 一屏（Windows 默认一格滚 3 行，一屏约 30 行）。
     *
     * 一次甩动最多翻一屏：再多了用户会「找不回刚才看到的地方」，而惯性是**没法中途刹车**的
     * （抬手后手指已经离开画面）。
     */
    const val INERTIA_MAX_NOTCHES: Int = 10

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

    /**
     * 速度 → 每格折算多少 dp（纯函数，双曲线，无拐点）。
     *
     * 锚点（与任务书一致）：400dp/s → 40dp；**800dp/s → 20dp**；1600dp/s 起 → 10dp（封顶）。
     * 用 `40 × 400 / v` 而不是分段线性：它让「速度翻倍、步长减半」对每一档都成立，
     * 而且连续无拐点 —— 分段插值在拐点处会有一个可感知的「台阶」。
     */
    fun stepDpForSpeed(speedDpPerSec: Float): Float {
        if (!speedDpPerSec.isFinite() || speedDpPerSec <= SLOW_SPEED_DP_PER_SEC) {
            return SLOW_STEP_DP
        }
        return (SLOW_STEP_DP * SLOW_SPEED_DP_PER_SEC / speedDpPerSec).coerceAtLeast(FAST_STEP_DP)
    }

    /**
     * 速度 → 相对「慢速步长」的倍率（1.0 = 不细化）。
     *
     * 单位无关：两个入参都是像素，比值把 density 消掉（生产路径的慢速步长就是 40dp×density）。
     * 判定器要的是「这一帧按多少比例缩短步长」，直接乘在注入的 [slowStepPx] 上即可。
     */
    fun stepMultiplier(speedPxPerSec: Float, slowStepPx: Float): Float {
        if (slowStepPx <= 0f || !speedPxPerSec.isFinite() || speedPxPerSec <= 0f) return 1f
        val speedDpPerSec = speedPxPerSec * SLOW_STEP_DP / slowStepPx
        return stepDpForSpeed(speedDpPerSec) / SLOW_STEP_DP
    }

    /** 从落手到此刻的两轴总位移里，哪一轴说了算（见 [AXIS_DOMINANCE_RATIO]）。 */
    fun axisOf(dx: Float, dy: Float): Axis = when {
        // 严格大于：零位移（两轴都是 0）要落在 BOTH，否则「还没动」会被判成横向。
        abs(dx) > abs(dy) * AXIS_DOMINANCE_RATIO -> Axis.HORIZONTAL
        abs(dy) > abs(dx) * AXIS_DOMINANCE_RATIO -> Axis.VERTICAL
        else -> Axis.BOTH
    }

    /**
     * 惯性累计格数：给定抬手速度与经过时间，**从甩出到该时刻一共**该发多少格（纯函数）。
     *
     * 交「累计值」而不是「这一段该发多少」：调用方的增量 = 本次累计 − 上次累计，
     * 于是掉帧、重复调用、以任何节奏轮询都不会多发或少发（幂等）。
     *
     * 位移用指数衰减积分 `∫v·e^(-t/τ)dt = v·τ·(1-e^(-t/τ))`；
     * 步长取**抬手那一刻**的步长：惯性是一次甩动的延续，不该在半路又变粗变细。
     */
    fun inertiaNotches(launchSpeedDpPerSec: Float, elapsedMs: Long): Int {
        if (!launchSpeedDpPerSec.isFinite()) return 0
        if (launchSpeedDpPerSec < INERTIA_MIN_SPEED_DP_PER_SEC) return 0
        if (elapsedMs <= 0L) return 0
        val ms = elapsedMs.coerceAtMost(INERTIA_MAX_DURATION_MS).toFloat()
        val travelDp = launchSpeedDpPerSec * (INERTIA_TAU_MS / 1000f) * (1f - exp(-ms / INERTIA_TAU_MS))
        return floor(travelDp / stepDpForSpeed(launchSpeedDpPerSec))
            .toInt()
            .coerceIn(0, INERTIA_MAX_NOTCHES)
    }
}
