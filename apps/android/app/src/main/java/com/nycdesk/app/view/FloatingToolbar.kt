package com.nycdesk.app.view

import java.util.Locale
import kotlin.math.roundToInt

/**
 * 浮动工具条的位置状态：落在可视区里的**归一化中心**（两个轴各 0..1）+ 是否收起。
 *
 * 为什么存归一化而不是像素：像素位置只在当次的屏幕方向里成立。存成「工具条中心在可用行程里的
 * 第几成」之后，转屏、换分辨率、进出沉浸式（状态栏高度会变）都只需要重新乘一次，不需要另存
 * 一份横屏坐标。这对同一台手机横竖切换是常态。
 *
 * 为什么两个轴都归一化：工具条要能停在**任意位置**（用户拿它避开正在看的那一块画面），
 * 所以横向也不能再用「贴左/贴右」两个取值表达。
 *
 * 为什么存**中心**而不是左上角：收起时工具条缩成一个小胶囊，尺寸变了；按中心记，
 * 展开/收起之间那一点不会跳，用户感觉是「同一个地方的东西变成/变回一条」。
 */
data class ToolbarAnchor(
    val xFraction: Double = 1.0,
    val yFraction: Double = 1.0,
    val collapsed: Boolean = false,
) {
    /** 落成 SharedPreferences 里的一个字符串（键少、可读、坏值可回落）。 */
    fun encode(): String =
        String.format(Locale.US, "%.4f,%.4f,", xFraction, yFraction) + (if (collapsed) "1" else "0")

    /**
     * 最小化 / 展开的唯一状态迁移入口。
     *
     * UI 只说「切到收起态」或「切一下」，不自己 `copy(collapsed = …)`：这个标志同时决定
     * 哪几个控件可见、工具条尺寸、以及落盘值，散在各处 copy 迟早出现「按钮藏了但状态没变」。
     */
    fun withCollapsed(collapsed: Boolean): ToolbarAnchor = copy(collapsed = collapsed)

    companion object {
        /** 默认贴右侧、贴底：单手拇指够得到，也不挡画面中间。 */
        val DEFAULT = ToolbarAnchor()

        /**
         * 解析持久化的锚点。任何一段坏掉都退回该段的默认值而不是整条作废 ——
         * 用户不该因为一个被手改坏的 prefs 值丢掉「工具条收起」这个状态。
         *
         * 兼容上一版格式（`left|right,y,0|1`，只吸左右边）：老用户升级后工具条不该跳回默认位置，
         * 于是把「贴左/贴右」读成 x=0 / x=1，纵向那一段照原样用。
         */
        fun decode(raw: String?): ToolbarAnchor {
            if (raw.isNullOrBlank()) return DEFAULT
            val parts = raw.split(',')
            val legacyX = when (parts.getOrNull(0)?.trim()?.lowercase(Locale.US)) {
                "left" -> 0.0
                "right" -> 1.0
                else -> null
            }
            // 两种格式的纵向都在第 2 段，只有横向的表示不同（side 名字 vs 归一化值）。
            val x = legacyX ?: fractionAt(parts, 0, DEFAULT.xFraction)
            val y = fractionAt(parts, 1, DEFAULT.yFraction)
            val collapsed = when (parts.getOrNull(2)?.trim()) {
                "1", "true" -> true
                "0", "false" -> false
                else -> DEFAULT.collapsed
            }
            return ToolbarAnchor(x, y, collapsed)
        }

        /** 取第 [index] 段当 0..1 的归一化值；缺段、非数、非有限值一律回落默认。 */
        private fun fractionAt(parts: List<String>, index: Int, fallback: Double): Double =
            parts.getOrNull(index)?.trim()?.toDoubleOrNull()
                ?.takeIf { it.isFinite() }
                ?.coerceIn(0.0, 1.0)
                ?: fallback
    }
}

/** 工具条左上角在可视区里的像素位置。 */
data class ToolbarPosition(val left: Int, val top: Int)

/**
 * 浮动工具条的摆放规则：松手处解析成归一化锚点、锚点反解成像素、合法区夹取。
 * 纯数学、零 `android.*` 依赖，JVM 单测可以把「拖到屏幕正中松手」「转屏后还是否在屏内」
 * 这些只能靠手点才发现的问题钉死。
 *
 * 两条不变量：
 *  1. 结果永远落在可视区内（四周留 [place] 的边距），哪怕工具条比可视区还宽/还高；
 *  2. 归一化与反解是**互逆**的（`place(normalize(...))` 落在松手的那一点，只差取整误差），
 *     否则每次松手工具条都会跳一小段。
 */
object FloatingToolbar {
    /**
     * 工具条描边宽度（dp）与颜色（30% 黑）。
     *
     * 为什么是描边而不是加深底色：65% 的通透度是定过的（要能看见底下的画面）。可问题是
     * 浮动条压在**亮画面**上时，65% 深底叠白会变成中灰，边界消失、`#E6EDF3` 的文字也就糊了。
     * 描边只解决「边界看不见」这一件事，代价最小；30% 黑而不是纯黑，是为了在浅色底上不显脏。
     *
     * 放在这里而不是 MainActivity：绘制是平台层的事，但「多粗、多黑」是设计参数，
     * 摆进纯 Kotlin 才能被 JVM 单测钉住（真机看像素太贵，密度一变就说不清）。
     */
    const val STROKE_DP: Int = 1
    const val STROKE_COLOR_ARGB: Int = 0x4D000000

    /**
     * 松手处 → 锚点。**不再强制吸左右边**：工具条停在用户放手的地方，
     * 只有在离边缘不到 [snapPx] 时才吸到边（那是「我到边了」的意图，不是「随便停」）。
     *
     * 上一版按工具条中心落在哪一半决定贴左还是贴右，等于把浮条钉死在两条边上 ——
     * 而用户要的正是「把它挪到不挡画面的地方」，中间区域才是常用位置。
     *
     * 收起态不是「这次拖动」决定的：拖动只改位置，不改用户的展开/收起选择。
     */
    fun normalize(
        centerX: Int,
        centerY: Int,
        barWidth: Int,
        barHeight: Int,
        boxWidth: Int,
        boxHeight: Int,
        marginPx: Int,
        snapPx: Int,
        current: ToolbarAnchor,
    ): ToolbarAnchor {
        val margin = marginPx.coerceAtLeast(0)
        val x = axisFraction(centerX, barWidth, boxWidth, margin)
        val y = axisFraction(centerY, barHeight, boxHeight, margin)
        return ToolbarAnchor(
            xFraction = snapFraction(x, barWidth, boxWidth, margin, snapPx),
            yFraction = snapFraction(y, barHeight, boxHeight, margin, snapPx),
            collapsed = current.collapsed,
        )
    }

    /**
     * 锚点 → 像素左上角（两个轴各自按中心反解，再夹进合法区）。
     *
     * 工具条比分给它的行程还大时（横屏 + 展开），退回上/左边距：宁可压住一点画面，
     * 也不许把工具条推到屏幕外——那等于用户再也点不到它。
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
        return ToolbarPosition(
            left = axisLeft(anchor.xFraction, barWidth, boxWidth, margin),
            top = axisLeft(anchor.yFraction, barHeight, boxHeight, margin),
        )
    }

    /** 中心坐标 → 该轴的归一化位置（0 = 贴起始边距，1 = 贴另一侧边距）。 */
    private fun axisFraction(center: Int, barSize: Int, boxSize: Int, margin: Int): Double {
        val (low, high) = centerRange(barSize, boxSize, margin)
        // 行程为零（工具条比可视区还大）：位置由 place 夹取决定，取中点最不容易让相邻两次计算跳。
        if (high <= low) return 0.5
        return ((center - low).toDouble() / (high - low)).coerceIn(0.0, 1.0)
    }

    /**
     * 离边缘不到 [snapPx] 时把该轴吸到边上，其余位置原样保留。
     *
     * 判据用**像素**而不是归一化值：8dp 在长屏和短屏上对应的比例不同，用户感觉到的却是同一个
     * 「到边了」的余量。
     */
    private fun snapFraction(
        fraction: Double,
        barSize: Int,
        boxSize: Int,
        margin: Int,
        snapPx: Int,
    ): Double {
        if (snapPx <= 0) return fraction
        val (low, high) = centerRange(barSize, boxSize, margin)
        if (high <= low) return fraction
        val maxLeft = (boxSize - margin - barSize).coerceAtLeast(margin)
        val left = (low + fraction * (high - low)).roundToInt() - barSize / 2
        return when {
            left - margin <= snapPx -> 0.0
            maxLeft - left <= snapPx -> 1.0
            else -> fraction
        }
    }

    /** 单轴：归一化位置 → 左上角像素（夹在 [margin, box - margin - bar] 之间）。 */
    private fun axisLeft(fraction: Double, barSize: Int, boxSize: Int, margin: Int): Int {
        val (low, high) = centerRange(barSize, boxSize, margin)
        if (high <= low) return margin
        val clamped = if (fraction.isFinite()) fraction.coerceIn(0.0, 1.0) else 1.0
        val center = low + clamped * (high - low)
        val maxLeft = (boxSize - margin - barSize).coerceAtLeast(margin)
        return (center.roundToInt() - barSize / 2).coerceIn(margin, maxLeft)
    }

    /** 工具条中心允许的行程：两端各留边距与半个工具条尺寸。 */
    private fun centerRange(barSize: Int, boxSize: Int, margin: Int): Pair<Int, Int> {
        val safeMargin = margin.coerceAtLeast(0)
        val low = safeMargin + barSize / 2
        val high = boxSize - safeMargin - barSize / 2
        return low to high
    }
}
