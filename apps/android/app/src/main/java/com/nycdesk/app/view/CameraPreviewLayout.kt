package com.nycdesk.app.view

/**
 * 摄像头画中画（PiP）的位置与尺寸：纯几何，零 `android.*` 依赖，JVM 单测钉死。
 *
 * 为什么需要它：2026-12-09 用户真机反馈「点击摄像头后没有视频界面和画面」—— 摄像头这一路
 * 当时**只做了开关与收帧计数，没有呈现**（`onCameraFrame` 从未被消费）。开关亮着而屏幕上
 * 什么都没有，用户只能判成「坏了」。所以这一版补的是「点了能看到画面」这件事本身。
 *
 * 三条判据（每条都有用例）：
 *  1. **贴右上角、按边距内缩**：桌面画面是主体，摄像头只是旁证；摆正中会挡住正在操作的区域。
 *  2. **尺寸按解码出来的真实宽高比**：640x480 的帧塞进 16:9 的框里会被拉伸，脸会变扁；
 *     宽高比未知时按 4:3（摄像头最常见的默认格式）。
 *  3. **永远落在 stage 内**：竖屏/横屏/分屏都可能把 stage 压得很窄，此时先保宽高比再缩高度，
 *     不许出现「一半在屏幕外」—— 那块面板没有别的地方可以拖回来。
 */
data class CameraPreviewRect(val left: Int, val top: Int, val width: Int, val height: Int) {
    val isEmpty: Boolean get() = width <= 0 || height <= 0
}

object CameraPreviewLayout {

    /** 预览宽度占 stage 宽度的比例。 */
    const val WIDTH_FRACTION = 0.38f

    /** 绝对上限：大屏平板上 38% 会大得离谱，预览不该比桌面画面的细节更重要。 */
    const val MAX_WIDTH_DP = 360

    /** 与屏幕边缘、顶部的间距。 */
    const val MARGIN_DP = 12

    /** 宽高比未知时的默认值（摄像头最常见的默认格式是 640x480）。 */
    const val DEFAULT_ASPECT = 4f / 3f

    /** 高度上限：竖屏窄高时预览不许占掉半屏以上。 */
    const val MAX_HEIGHT_FRACTION = 0.5f

    /**
     * 小窗底部**控件条**的高度（label 与 × 住在这里）。
     *
     * 2026-12-10 真机「画面显示不全」：实测 × 压在画面右上角 77×77px、label 条压住画面最后一截
     * （右下角标记被盖成 30% 亮度）。控件盖在画面上就是另一种「切边」，所以画面区与控件区必须
     * 分开。28dp = × 原来的触摸目标，不许变小。
     */
    const val BAR_DP = 28

    /** 控件条的像素高：面板总高 = 画面高 + 它。 */
    fun barPx(density: Float): Int =
        (BAR_DP * (if (density > 0f) density else 1f)).toInt().coerceAtLeast(1)

    /** 面板总高 = 画面高 + 控件条。写成 `picture.height` 就是把控件条叠回画面上。 */
    fun panelHeight(picture: CameraPreviewRect, density: Float): Int =
        picture.height + barPx(density)

    /**
     * 算出**画面区**矩形（不含底部控件条）；[aspect] = 宽 / 高（非法值按默认比例）。
     * 调用方据此摆面板 (width, height + [barPx])：面板直接等于它再把控件叠上去就会盖掉画面。
     */
    fun rect(stageW: Int, stageH: Int, aspect: Float, density: Float): CameraPreviewRect {
        if (stageW <= 0 || stageH <= 0) {
            return CameraPreviewRect(0, 0, 0, 0)
        }
        val scale = if (density > 0f) density else 1f
        val margin = (MARGIN_DP * scale).toInt()
        val maxWidth = (MAX_WIDTH_DP * scale).toInt()
        val usable = (stageW - margin * 2).coerceAtLeast(1)
        var width = (stageW * WIDTH_FRACTION).toInt().coerceAtMost(maxWidth).coerceAtMost(usable)
        if (width < 1) {
            width = 1
        }
        val safeAspect = if (aspect.isFinite() && aspect > 0.2f && aspect < 5f) aspect else DEFAULT_ASPECT
        var height = (width / safeAspect).toInt()
        val maxHeight = (stageH * MAX_HEIGHT_FRACTION).toInt().coerceAtLeast(1)
        if (height > maxHeight) {
            // 先保宽高比再缩：把框直接压扁等于给用户一张变形的脸，比小一点更糟。
            height = maxHeight
            width = (height * safeAspect).toInt().coerceAtMost(usable).coerceAtLeast(1)
        }
        if (height < 1) {
            height = 1
        }
        val left = (stageW - width - margin).coerceAtLeast(0)
        val top = margin.coerceAtMost((stageH - height).coerceAtLeast(0))
        return CameraPreviewRect(left, top, width, height)
    }
}
