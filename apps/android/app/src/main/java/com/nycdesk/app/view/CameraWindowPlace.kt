package com.nycdesk.app.view

/**
 * 摄像头浮窗的摆放：位置与宽度都按**可视区比例**存 —— 转屏、换分辨率、分屏之后仍然成立。
 *
 * 用户 2026-12-14：「显示画布不是浮动的可移动，也不能进行缩放，所以显示不全。」改前画布是
 * 通道卡里一条固定高度（200dp）的矩形：既挪不动，也放不大，640x480 的画面在宽扁的卡片里
 * 只占中间一条。
 *
 * 判据四条（纯几何，JVM 单测钉死）：
 *  1. **永远在可视区内**：拖动/缩放/还原都不能把窗口推到屏幕外（推出去就再也点不到它）。
 *  2. **缩放宽高比不变**：窗口高度由宽度推出（画面比例 + 标题条），pinch 只改宽度。
 *  3. **有上下限**：太小看不清脸，太大等于遮住整块桌面。
 *  4. **持久化单位是比例**：绝对像素在转屏后会把窗口摆到屏幕外。
 */
data class CameraWindowPlace(
    val leftFraction: Float,
    val topFraction: Float,
    val widthFraction: Float,
)

/**
 * 浮窗所处的可视区：宽高、画面比例、标题条高度四个值永远一起用（拖动、缩放、摆放都需要全部），
 * 所以打成一个值对象而不是四个平铺参数。
 */
data class CameraViewport(
    val width: Int,
    val height: Int,
    val aspect: Float,
    val barPx: Int,
) {
    /** 尺寸还没落定（首帧前 / 分屏中）时不能算几何。 */
    val isUsable: Boolean get() = width > 0 && height > 0
}

/** 浮窗在可视区里的像素矩形（含标题条）。 */
data class CameraWindowRect(val left: Int, val top: Int, val width: Int, val height: Int) {
    val isEmpty: Boolean get() = width <= 0 || height <= 0
}

object CameraWindowLayout {

    /** 最小窗口宽度：再小就看不清人脸了（约占可视区宽度 28%）。 */
    const val MIN_WIDTH_FRACTION = 0.28f

    /**
     * 最大宽度：允许放大到 92%（用户 2026-12-15：「尺寸定死了，没有更大的放大」——上限不能卡
     * 到看不清）。「挡住视频内容」那个问题不靠限宽解决：根因是窗口缩放后没重算 letterbox，
     * 画面被裁掉一块（见 `CameraCanvasView` 的 layout 监听），已经修在那一层。
     */
    const val MAX_WIDTH_FRACTION = 0.92f

    const val DEFAULT_WIDTH_FRACTION = 0.34f

    /** 画面比例未知时的默认值（摄像头最常见的 640x480）。 */
    const val DEFAULT_ASPECT = 4f / 3f

    fun defaultPlace(): CameraWindowPlace =
        CameraWindowPlace(
            leftFraction = (1f - DEFAULT_WIDTH_FRACTION) / 2f,
            topFraction = 0.1f,
            widthFraction = DEFAULT_WIDTH_FRACTION,
        )

    /** 只接受有限、在范围内的比例；坏值退回默认（手改配置/旧版本残留都会出现坏值）。 */
    fun decode(leftFraction: Float, topFraction: Float, widthFraction: Float): CameraWindowPlace {
        val width = if (widthFraction.isFinite()) {
            widthFraction.coerceIn(MIN_WIDTH_FRACTION, MAX_WIDTH_FRACTION)
        } else {
            DEFAULT_WIDTH_FRACTION
        }
        val maxLeft = (1f - width).coerceAtLeast(0f)
        val left = if (leftFraction.isFinite()) {
            leftFraction.coerceIn(0f, maxLeft)
        } else {
            maxLeft / 2f
        }
        val top = if (topFraction.isFinite()) topFraction.coerceIn(0f, 1f) else 0.1f
        return CameraWindowPlace(left, top, width)
    }

    fun safeAspect(aspect: Float): Float =
        if (aspect.isFinite() && aspect > 0.2f && aspect < 5f) aspect else DEFAULT_ASPECT

    fun rect(place: CameraWindowPlace, viewport: CameraViewport): CameraWindowRect {
        if (!viewport.isUsable) return CameraWindowRect(0, 0, 0, 0)
        val boundsWidth = viewport.width
        val boundsHeight = viewport.height
        val aspect = safeAspect(viewport.aspect)
        val bar = viewport.barPx.coerceAtLeast(0)
        // 宽度上限必须同时受横向和纵向约束。只按屏幕宽度放大时，横屏里 4:3 摄像头
        // 会出现「窗口高度大于可视区」：top 被夹到 0，但底部仍越界，标题栏/按钮被挤出屏幕。
        val heightLimitedWidth = ((boundsHeight - bar).coerceAtLeast(1) * aspect).toInt()
        val maxWidth = minOf(boundsWidth, heightLimitedWidth).coerceAtLeast(1)
        val width = (place.widthFraction * boundsWidth).toInt().coerceIn(1, maxWidth)
        val height = (width / aspect).toInt() + bar
        val left = (place.leftFraction * boundsWidth).toInt()
            .coerceIn(0, (boundsWidth - width).coerceAtLeast(0))
        val top = (place.topFraction * boundsHeight).toInt()
            .coerceIn(0, (boundsHeight - height).coerceAtLeast(0))
        return CameraWindowRect(left, top, width, height)
    }

    fun drag(
        place: CameraWindowPlace,
        dxPx: Int,
        dyPx: Int,
        viewport: CameraViewport,
    ): CameraWindowPlace {
        val current = rect(place, viewport)
        if (current.isEmpty) return place
        val left = (current.left + dxPx).coerceIn(0, (viewport.width - current.width).coerceAtLeast(0))
        val top = (current.top + dyPx).coerceIn(0, (viewport.height - current.height).coerceAtLeast(0))
        return CameraWindowPlace(
            leftFraction = left.toFloat() / viewport.width,
            topFraction = top.toFloat() / viewport.height,
            widthFraction = place.widthFraction,
        )
    }

    fun scale(
        place: CameraWindowPlace,
        factor: Float,
        viewport: CameraViewport,
    ): CameraWindowPlace {
        if (!viewport.isUsable || !isUsableFactor(factor)) return place
        val safe = safeAspect(viewport.aspect)
        val current = rect(place, viewport)
        val heightLimitedWidth = ((viewport.height - viewport.barPx).coerceAtLeast(1) * safe).toInt()
        val maxWidth = minOf(
            (MAX_WIDTH_FRACTION * viewport.width).toInt().coerceAtLeast(1),
            heightLimitedWidth,
            viewport.width,
        ).coerceAtLeast(1)
        val minWidth = minOf((MIN_WIDTH_FRACTION * viewport.width).toInt().coerceAtLeast(1), maxWidth)
        val target = (current.width * factor).toInt().coerceIn(minWidth, maxWidth)
        val height = (target / safe).toInt() + viewport.barPx.coerceAtLeast(0)
        // 以窗口中心为锚：pinch 时用户盯着的就是画面中心，锚点跑到角上会让画面"游走"。
        val centerX = current.left + current.width / 2
        val centerY = current.top + current.height / 2
        val left = (centerX - target / 2).coerceIn(0, (viewport.width - target).coerceAtLeast(0))
        val top = (centerY - height / 2).coerceIn(0, (viewport.height - height).coerceAtLeast(0))
        return CameraWindowPlace(
            leftFraction = left.toFloat() / viewport.width,
            topFraction = top.toFloat() / viewport.height,
            widthFraction = target.toFloat() / viewport.width,
        )
    }

    private fun isUsableFactor(factor: Float): Boolean = factor.isFinite() && factor > 0f
}
