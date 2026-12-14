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

/** 浮窗在可视区里的像素矩形（含标题条）。 */
data class CameraWindowRect(val left: Int, val top: Int, val width: Int, val height: Int) {
    val isEmpty: Boolean get() = width <= 0 || height <= 0
}

object CameraWindowLayout {

    /** 最小窗口宽度：再小就看不清人脸了（约占可视区宽度 28%）。 */
    const val MIN_WIDTH_FRACTION = 0.28f

    /** 最大宽度：再大就等于把被控桌面盖住了（92%）。 */
    const val MAX_WIDTH_FRACTION = 0.92f

    const val DEFAULT_WIDTH_FRACTION = 0.46f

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

    fun rect(
        place: CameraWindowPlace,
        boundsWidth: Int,
        boundsHeight: Int,
        aspect: Float,
        barPx: Int,
    ): CameraWindowRect {
        if (boundsWidth <= 0 || boundsHeight <= 0) return CameraWindowRect(0, 0, 0, 0)
        val width = (place.widthFraction * boundsWidth).toInt().coerceAtLeast(1)
        val height = (width / safeAspect(aspect)).toInt() + barPx.coerceAtLeast(0)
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
        boundsWidth: Int,
        boundsHeight: Int,
        aspect: Float,
        barPx: Int,
    ): CameraWindowPlace {
        val current = rect(place, boundsWidth, boundsHeight, aspect, barPx)
        if (current.isEmpty) return place
        val left = (current.left + dxPx).coerceIn(0, (boundsWidth - current.width).coerceAtLeast(0))
        val top = (current.top + dyPx).coerceIn(0, (boundsHeight - current.height).coerceAtLeast(0))
        return CameraWindowPlace(
            leftFraction = left.toFloat() / boundsWidth,
            topFraction = top.toFloat() / boundsHeight,
            widthFraction = place.widthFraction,
        )
    }

    fun scale(
        place: CameraWindowPlace,
        factor: Float,
        boundsWidth: Int,
        boundsHeight: Int,
        aspect: Float,
        barPx: Int,
    ): CameraWindowPlace {
        if (boundsWidth <= 0 || boundsHeight <= 0 || !factor.isFinite() || factor <= 0f) return place
        val safe = safeAspect(aspect)
        val current = rect(place, boundsWidth, boundsHeight, safe, barPx)
        val minWidth = (MIN_WIDTH_FRACTION * boundsWidth).toInt().coerceAtLeast(1)
        val maxWidth = (MAX_WIDTH_FRACTION * boundsWidth).toInt().coerceAtLeast(minWidth)
        val target = (current.width * factor).toInt().coerceIn(minWidth, maxWidth)
        val height = (target / safe).toInt() + barPx.coerceAtLeast(0)
        // 以窗口中心为锚：pinch 时用户盯着的就是画面中心，锚点跑到角上会让画面"游走"。
        val centerX = current.left + current.width / 2
        val centerY = current.top + current.height / 2
        val left = (centerX - target / 2).coerceIn(0, (boundsWidth - target).coerceAtLeast(0))
        val top = (centerY - height / 2).coerceIn(0, (boundsHeight - height).coerceAtLeast(0))
        return CameraWindowPlace(
            leftFraction = left.toFloat() / boundsWidth,
            topFraction = top.toFloat() / boundsHeight,
            widthFraction = target.toFloat() / boundsWidth,
        )
    }
}
