package com.nycdesk.app.view

/**
 * 当前显示的这一帧覆盖**桌面上哪一块**（归一化 0..1，相对被控端的采集帧）。
 *
 * 为什么需要它：被控端按可视区裁剪之后（schema_rev 22），主控端手里的帧不再代表整块
 * 桌面，而是桌面里的一小块。触摸点先落到帧上，再落到桌面 —— 少了这一层换算，
 * 「放大后点击」就会整体偏到屏幕左上角，而且偏多少取决于裁在哪儿，看起来毫无规律。
 *
 * 为什么是归一化而不是像素：主控端不知道被控端的桌面分辨率，也不该知道（换分辨率、
 * 换显示器、DPI 缩放都会让像素坐标失效）。归一化在整个链路里只有一次换算，
 * 就是被控端的 DisplayMap。
 *
 * 与本端控件的尺寸无关，所以视频面与输入面可以各自算自己的内容矩形。
 */
data class SourceRect(
    val left: Double,
    val top: Double,
    val width: Double,
    val height: Double,
) {
    val isFull: Boolean
        get() = left == 0.0 && top == 0.0 && width == 1.0 && height == 1.0

    /** 帧内比例 u/v（0..1）→ 桌面归一比例。夹紧：黑边与浮点误差都不该传出 0..1 之外。 */
    fun toDesktop(u: Double, v: Double): Pair<Double, Double> {
        val du = if (u.isNaN()) 0.0 else u.coerceIn(0.0, 1.0)
        val dv = if (v.isNaN()) 0.0 else v.coerceIn(0.0, 1.0)
        return (left + du * width).coerceIn(0.0, 1.0) to (top + dv * height).coerceIn(0.0, 1.0)
    }

    /** 桌面归一比例 → 帧内比例（画准星/光标叠加层要用，是 [toDesktop] 的反解）。 */
    fun toFrame(xRatio: Double, yRatio: Double): Pair<Double, Double> {
        val u = if (width > 0.0) (xRatio - left) / width else 0.0
        val v = if (height > 0.0) (yRatio - top) / height else 0.0
        return (if (u.isNaN()) 0.0 else u.coerceIn(0.0, 1.0)) to
            (if (v.isNaN()) 0.0 else v.coerceIn(0.0, 1.0))
    }

    companion object {
        /** 整帧（没有裁剪）：改之前的唯一形态。 */
        val FULL: SourceRect = SourceRect(0.0, 0.0, 1.0, 1.0)

        /**
         * 由被控端回报的裁剪窗口还原（crop / source）。
         *
         * 退化输入（源尺寸为 0、裁剪窗口为空、越界）一律回整帧：宁可显示整块桌面让人自己
         * 缩放，也不要按一个错的比例把画面和落点一起带偏 —— 那种错没有日志，只有"点不准"。
         */
        fun fromCrop(
            sourceWidth: Int,
            sourceHeight: Int,
            cropX: Int,
            cropY: Int,
            cropWidth: Int,
            cropHeight: Int,
        ): SourceRect {
            if (sourceWidth <= 0 || sourceHeight <= 0 || cropWidth <= 0 || cropHeight <= 0) {
                return FULL
            }
            val left = cropX.toDouble() / sourceWidth
            val top = cropY.toDouble() / sourceHeight
            val width = cropWidth.toDouble() / sourceWidth
            val height = cropHeight.toDouble() / sourceHeight
            if (left < 0.0 || top < 0.0 || left + width > 1.0001 || top + height > 1.0001) {
                return FULL
            }
            return SourceRect(left, top, width, height)
        }
    }
}
