package com.nycdesk.app.view

import java.util.Locale
import kotlin.math.roundToInt

/** 工具条贴哪一侧：松手后吸附到最近的左/右边缘（上下不吸附，纵向由用户自己选高度）。 */
enum class ToolbarSide { LEFT, RIGHT }

/**
 * 浮动工具条的位置状态：贴哪一边 + 纵向落点（归一化）+ 是否收起。
 *
 * 为什么纵向存**归一化**而不是像素：像素位置只在当次的屏幕方向里成立。存成「工具条中心
 * 在可用纵向行程里的第几成」之后，转屏、换分辨率、进出沉浸式（状态栏高度会变）都只需要
 * 重新乘一次，不需要另存一份横屏坐标。这对同一台手机横竖切换是常态。
 *
 * 为什么存**中心**而不是顶边：收起时工具条会缩成一个抓手，高度变了；按中心记，展开/收起
 * 之间那一点不会跳，用户感觉是「同一个地方的东西变成/变回一条」。
 */
data class ToolbarAnchor(
    val side: ToolbarSide = ToolbarSide.RIGHT,
    val centerFraction: Double = 1.0,
    val collapsed: Boolean = false,
) {
    /** 落成 SharedPreferences 里的一个字符串（键少、可读、坏值可回落）。 */
    fun encode(): String =
        "${side.name.lowercase(Locale.US)},${String.format(Locale.US, "%.4f", centerFraction)}," +
            (if (collapsed) "1" else "0")

    companion object {
        /** 默认贴右侧、贴底：单手拇指够得到，也不挡画面中间。 */
        val DEFAULT = ToolbarAnchor()

        /**
         * 解析持久化的锚点。任何一段坏掉都退回该段的默认值而不是整条作废 ——
         * 用户不该因为一个被手改坏的 prefs 值丢掉「工具条收起」这个状态。
         */
        fun decode(raw: String?): ToolbarAnchor {
            if (raw.isNullOrBlank()) return DEFAULT
            val parts = raw.split(',')
            val side = when (parts.getOrNull(0)?.trim()?.lowercase(Locale.US)) {
                "left" -> ToolbarSide.LEFT
                "right" -> ToolbarSide.RIGHT
                else -> DEFAULT.side
            }
            val fraction = parts.getOrNull(1)?.trim()?.toDoubleOrNull()
                ?.takeIf { it.isFinite() }
                ?.coerceIn(0.0, 1.0)
                ?: DEFAULT.centerFraction
            val collapsed = when (parts.getOrNull(2)?.trim()) {
                "1", "true" -> true
                "0", "false" -> false
                else -> DEFAULT.collapsed
            }
            return ToolbarAnchor(side, fraction, collapsed)
        }
    }
}

/** 工具条左上角在可视区里的像素位置。 */
data class ToolbarPosition(val left: Int, val top: Int)

/**
 * 浮动工具条的摆放规则：吸附、坐标解析、合法区夹取。纯数学、零 `android.*` 依赖，
 * JVM 单测可以把「拖到左上角松手」「转屏后还是否在屏内」这些只能靠手点才发现的问题钉死。
 *
 * 两条不变量：
 *  1. 结果永远落在可视区内（四周留 [place] 的边距），哪怕工具条比可视区还宽/还高；
 *  2. 纵向归一化与解析是**互逆**的（`place(snapToEdge(...))` 落在松手的那一点），
 *     否则每次松手工具条都会往上/往下跳一小段。
 */
object FloatingToolbar {
    /**
     * 松手后吸附：按工具条**中心**落在可视区的哪一半决定贴左还是贴右，纵向按中心归一化。
     *
     * 只吸左右、不吸上下：左右吸边是为了「贴边不挡中间」，上下吸边会把工具条钉在状态条或
     * 控制面板上，反而挡住用户想看的那一块。纵向完全交给用户。
     *
     * 归一化的分母是**可用行程**（[centerRange]）而不是整个高度：这样 `place` 用同一段行程
     * 反解就能精确回到松手的位置。
     */
    fun snapToEdge(
        centerX: Int,
        centerY: Int,
        barHeight: Int,
        boxWidth: Int,
        boxHeight: Int,
        marginPx: Int,
        current: ToolbarAnchor,
    ): ToolbarAnchor {
        val side = if (boxWidth > 0 && centerX < boxWidth / 2) ToolbarSide.LEFT else ToolbarSide.RIGHT
        val (low, high) = centerRange(barHeight, boxHeight, marginPx)
        val fraction = if (high > low) {
            ((centerY - low).toDouble() / (high - low)).coerceIn(0.0, 1.0)
        } else {
            current.centerFraction
        }
        // 收起态不是「这次拖动」决定的：拖动只改位置，不改用户的展开/收起选择。
        return ToolbarAnchor(side, fraction, current.collapsed)
    }

    /**
     * 锚点 → 像素左上角。
     *
     * 纵向按中心反解：fraction = 0 时中心贴可视区上边距，= 1 时贴下边距；
     * 工具条比分给它的高度还高时（横屏 + 展开），顶边落在上边距，宁可压住一点画面
     * 也不许把工具条推到屏幕外（那等于用户再也点不到它）。
     */
    fun place(
        anchor: ToolbarAnchor,
        barWidth: Int,
        barHeight: Int,
        boxWidth: Int,
        boxHeight: Int,
        marginPx: Int,
    ): ToolbarPosition {
        val margin = marginPx.coerceAtLeast(0)
        val fraction = if (anchor.centerFraction.isFinite()) {
            anchor.centerFraction.coerceIn(0.0, 1.0)
        } else {
            1.0
        }
        val (low, high) = centerRange(barHeight, boxHeight, margin)
        val top = if (high > low) {
            val center = low + fraction * (high - low)
            (center.roundToInt() - barHeight / 2).coerceIn(low - barHeight / 2, high - barHeight / 2)
        } else {
            margin
        }
        // 工具条比可视区宽时也退回左边距：右边距那条会算出负数，等于把它推出屏幕左侧。
        val maxLeft = boxWidth - barWidth - margin
        val left = when (anchor.side) {
            ToolbarSide.LEFT -> margin
            ToolbarSide.RIGHT -> maxLeft.coerceAtLeast(margin)
        }
        return ToolbarPosition(left, top)
    }

    /** 工具条中心允许的纵向行程：两端各留边距与半个工具条高。 */
    private fun centerRange(barHeight: Int, boxHeight: Int, marginPx: Int): Pair<Int, Int> {
        val margin = marginPx.coerceAtLeast(0)
        val low = margin + barHeight / 2
        val high = boxHeight - margin - barHeight / 2
        return low to high
    }
}
