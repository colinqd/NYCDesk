package com.nycdesk.app.view

import kotlin.math.roundToInt

/**
 * 滚轮条的几何：贴右缘中段、约 40dp 宽、屏高约 45%、透明度约 40%。
 *
 * 纯 Kotlin（零 `android.*` 依赖），单测可直接钉住转屏/小屏下的边界夹取：
 * 任何尺寸下矩形都落在 stage 内，且右边缘始终贴着 stage 右边缘。
 */
object WheelBarLayout {
    /** 条宽（dp）。 */
    const val WIDTH_DP: Int = 40

    /** 条高占 stage 高度的比例。 */
    const val HEIGHT_FRACTION: Float = 0.45f

    /** 整条透明度：半透明压在画面上，远端内容仍透得出来。 */
    const val ALPHA: Float = 0.40f

    /**
     * 在 [stageWidth]×[stageHeight]（像素）的舞台上摆出滚轮条矩形。
     *
     * 退化尺寸（0/负/非法 density）返回空矩形；小屏上宽高各自夹进 stage，绝不越界。
     */
    fun rect(stageWidth: Int, stageHeight: Int, density: Float): DockRect {
        if (stageWidth <= 0 || stageHeight <= 0) return DockRect(0, 0, 0, 0)
        if (!density.isFinite() || density <= 0f) return DockRect(0, 0, 0, 0)
        val width = UiPalette.px(WIDTH_DP, density).coerceIn(1, stageWidth)
        val height = (stageHeight * HEIGHT_FRACTION).roundToInt().coerceIn(1, stageHeight)
        val left = (stageWidth - width).coerceAtLeast(0)
        val top = ((stageHeight - height) / 2).coerceIn(0, (stageHeight - height).coerceAtLeast(0))
        return DockRect(left, top, left + width, top + height)
    }
}
