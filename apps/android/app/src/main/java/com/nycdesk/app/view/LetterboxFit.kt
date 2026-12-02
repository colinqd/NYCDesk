package com.nycdesk.app.view

/**
 * 远端画面在可视区域里的**实际内容矩形**（letterbox 之后，不含黑边）。
 *
 * 与桌面端 `letterbox_fit.dart` 同一套口径，两端必须算出同样的结果——否则同一个
 * 远端画面在两端的点击落点会不一致，用户换端就会觉得「点击位置跑了」。
 *
 * 为什么必须相对内容矩形而不是控件矩形：拉伸填满时两者恰好重合，一旦保持宽高比
 * 就会出现黑边，此时按控件矩形归一化会整体偏移一段黑边宽度，离中心越远误差越大。
 *
 * 本文件**不得** import 任何 `android.*` 类型：几何是纯数学，放 JVM 单测里跑得比
 * 模拟器快得多，也能把边界（0 / 中心 / 满量程、极端窄、零尺寸）全部钉死。
 */
data class LetterboxFit(
    /** 内容宽度（像素，已扣除左右黑边）。 */
    val contentWidth: Double,
    /** 内容高度（像素，已扣除上下黑边）。 */
    val contentHeight: Double,
    /** 内容左上角相对控件左上角的 x 偏移（左黑边宽度）。 */
    val offsetX: Double,
    /** 内容左上角相对控件左上角的 y 偏移（上黑边高度）。 */
    val offsetY: Double,
    /**
     * 这一帧覆盖桌面上的哪一块（schema_rev 22 裁剪之后不再是整屏）。
     *
     * 为什么挂在 Fit 上而不是让调用方自己再换算一次：归一化出口只有 [normalize] 一个，
     * 把它拆成"先算帧内比例、再套 source"两步，就一定会有调用点漏掉第二步 ——
     * 而漏掉的表现是"裁剪后点击偏到左上角"，本端自测完全看不出来（本端点哪儿发哪儿）。
     */
    val source: SourceRect = SourceRect.FULL,
) {
    val isEmpty: Boolean
        get() = contentWidth <= 0.0 || contentHeight <= 0.0

    /**
     * 把控件内的坐标换算成 0..10000 的归一化坐标。
     *
     * 落在黑边里的触摸**夹到边界**而不是丢弃：用户点黑边通常是想点画面最边上
     * 那个东西，夹到边缘比「点了没反应」更符合预期，也避免越界值传到远端。
     */
    fun normalize(x: Double, y: Double): Pair<Int, Int> {
        if (isEmpty) return 0 to 0
        val u = (x - offsetX) / contentWidth
        val v = (y - offsetY) / contentHeight
        // 先落到**帧内** 0..1，再经 source 换成桌面 0..1。夹紧放在 toDesktop 里做：
        // 黑边里的点击要落到桌面边缘，不能因为 source 有偏移就落到别处去。
        val (desktopU, desktopV) = source.toDesktop(safeRatio(u), safeRatio(v))
        return toNorm(desktopU) to toNorm(desktopV)
    }

    /** 归一化坐标反算回控件内坐标（画准星/光标叠加层要用）。 */
    fun denormalize(xNorm: Int, yNorm: Int): Pair<Double, Double> {
        val desktopU = xNorm.coerceIn(0, NORM_MAX).toDouble() / NORM_MAX
        val desktopV = yNorm.coerceIn(0, NORM_MAX).toDouble() / NORM_MAX
        val (u, v) = source.toFrame(desktopU, desktopV)
        return (offsetX + u * contentWidth) to (offsetY + v * contentHeight)
    }

    companion object {
        /** 协议归一化坐标上限，与 `InputMapper.NORM_MAX` 一致。 */
        const val NORM_MAX: Int = 10000

        /** 未知远端分辨率时的兜底比例（16:9）。 */
        const val DEFAULT_ASPECT: Double = 16.0 / 9.0

        /**
         * 在 [boxWidth] × [boxHeight] 的可视区内，按 [aspectRatio]（宽/高）做 contain 适配。
         *
         * 比例非法（NaN / 0 / 负数 / 无穷）时退化为「填满可视区」：宁可轻微变形，
         * 也不能因为一个坏参数让画面塌成 0 尺寸——那种界面看起来像崩了。
         */
        fun contain(boxWidth: Double, boxHeight: Double, aspectRatio: Double): LetterboxFit {
            val w = if (boxWidth.isFinite() && boxWidth > 0.0) boxWidth else 0.0
            val h = if (boxHeight.isFinite() && boxHeight > 0.0) boxHeight else 0.0
            if (w <= 0.0 || h <= 0.0) {
                return LetterboxFit(0.0, 0.0, 0.0, 0.0)
            }
            if (!aspectRatio.isFinite() || aspectRatio <= 0.0) {
                return LetterboxFit(w, h, 0.0, 0.0)
            }
            val boxAspect = w / h
            return if (boxAspect > aspectRatio) {
                // 可视区更宽 → 高度顶满，左右留黑边。
                val contentWidth = h * aspectRatio
                LetterboxFit(contentWidth, h, (w - contentWidth) / 2.0, 0.0)
            } else {
                // 可视区更高（或相等）→ 宽度顶满，上下留黑边。
                val contentHeight = w / aspectRatio
                LetterboxFit(w, contentHeight, 0.0, (h - contentHeight) / 2.0)
            }
        }

        /** 远端宽高比；缺失或非法时退回 [DEFAULT_ASPECT]。 */
        fun aspectRatioOf(width: Int?, height: Int?): Double {
            if (width == null || height == null || width <= 0 || height <= 0) {
                return DEFAULT_ASPECT
            }
            return width.toDouble() / height.toDouble()
        }

        /** NaN / 非有限值一律当 0：coerceIn 对 NaN 不生效（比较全为 false），放它进去会传染整条链路。 */
        internal fun safeRatio(ratio: Double): Double =
            if (!ratio.isFinite()) 0.0 else ratio.coerceIn(0.0, 1.0)

        private fun toNorm(ratio: Double): Int {
            // NaN 会穿过 coerceIn（NaN 的比较全为 false），先拦掉再夹。
            if (ratio.isNaN()) return 0
            val bounded = ratio.coerceIn(0.0, 1.0)
            return Math.round(bounded * NORM_MAX).toInt().coerceIn(0, NORM_MAX)
        }
    }
}
