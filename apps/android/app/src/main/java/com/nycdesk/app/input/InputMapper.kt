package com.nycdesk.app.input

import kotlin.math.ceil
import kotlin.math.floor

/**
 * 纯 Kotlin 输入映射：坐标口径与协议 `session.input` 的 `x_norm`/`y_norm` 一致（0..10000）。
 *
 * 纪律：本文件**不得** import 任何 `android.*` 类型，保证无模拟器也能在 JVM 单测里直接验证；
 * `MotionEvent` 的读取与坐标归一化在 platform 层（`InputPadView` / `LetterboxFit`），
 * 本类保留协议刻度常量与纯函数映射供单测与协议层共用。
 *
 * 舍入语义：四舍五入且 0.5 远离零（-0.5 → -1），与「触摸坐标四舍五入」的直觉一致。
 */
object InputMapper {
    /** 协议归一化坐标上限（`x_norm`/`y_norm` 为 0..10000 的整数）。 */
    const val NORM_MAX: Int = 10000

    /** 协议归一化坐标下限。 */
    const val NORM_MIN: Int = 0

    /** 绝对坐标（0..1）→ 协议归一化坐标（0..10000），越界夹紧。 */
    fun normalize(value: Double): Int {
        if (value.isNaN()) return NORM_MIN
        val unit = value.coerceIn(0.0, 1.0)
        return roundHalfAwayFromZero(unit * NORM_MAX)
    }

    /** 成对映射，避免调用方对 x/y 各写一遍夹紧逻辑。 */
    fun normalizePair(x: Double, y: Double): NormalizedPoint =
        NormalizedPoint(x = normalize(x), y = normalize(y))
}

/** 相对位移的合理量级上限，仅用于避免 Double→Int 溢出，不是业务阈值。 */
private const val DELTA_LIMIT: Double = 1_000_000.0

/** 四舍五入且 0.5 远离零；非有限值按 0 处理。 */
private fun roundHalfAwayFromZero(value: Double): Int {
    if (!value.isFinite()) return 0
    val bounded = value.coerceIn(-DELTA_LIMIT, DELTA_LIMIT)
    return if (bounded >= 0) {
        floor(bounded + 0.5).toInt()
    } else {
        ceil(bounded - 0.5).toInt()
    }
}

/** 协议归一化绝对坐标（0..10000）。 */
data class NormalizedPoint(val x: Int, val y: Int)

/** 协议归一化相对位移（可为负）。 */
data class NormalizedDelta(val dx: Int, val dy: Int)

/**
 * 相对位移累积器：鼠标/触摸的亚像素增量先累加，取用时一次性舍入并清零。
 *
 * 为什么不在每次事件里直接取整：高采样率鼠标的单位增量常小于 1，逐次取整会整段丢失。
 */
class RelativeAccumulator {
    var accumulatedX: Double = 0.0
        private set

    var accumulatedY: Double = 0.0
        private set

    fun add(deltaX: Double, deltaY: Double) {
        accumulatedX += deltaX
        accumulatedY += deltaY
    }

    /** 取走累积量（四舍五入）并把累积器清零。 */
    fun drain(): NormalizedDelta {
        val delta = NormalizedDelta(
            dx = roundHalfAwayFromZero(accumulatedX),
            dy = roundHalfAwayFromZero(accumulatedY),
        )
        reset()
        return delta
    }

    fun reset() {
        accumulatedX = 0.0
        accumulatedY = 0.0
    }
}
