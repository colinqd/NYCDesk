package com.nycdesk.app.view

import kotlin.math.abs

/**
 * 远端画面在本端可视区里的几何状态：宽高比 + 本地缩放 + 缩放锚点。
 *
 * 为什么单独抽出来：视频 SurfaceView 与输入采集板是两个尺寸不同的控件，却必须给出
 * **同一块**远端区域——否则「看见的」和「点到的」会对不上。把状态收成「归一化锚点 +
 * 缩放倍数」之后，任意尺寸的控件都能各自算出自己的内容矩形（[fit]），而锚点在归一化
 * 空间里与控件尺寸无关。
 *
 * 纯数学、零 `android.*` 依赖：JVM 单测可以逐次捏合地驱动它，把「反复缩放会漂移」这种
 * 只能靠手感才发现的问题钉死。
 *
 * 已知边界：缩放 > 1 时内容矩形大于可视区，本端只能操作**可见的那一部分**——双指平移已经
 * 分配给滚轮，没有再做「放大后拖动画面」的手势。缩小或复位即恢复全范围。
 */
class RemoteViewport(
    private val minScale: Double = MIN_SCALE,
    private val maxScale: Double = MAX_SCALE,
) {
    /** 远端画面宽高比（宽/高）；未知时按 16:9 兜底。 */
    var aspectRatio: Double = LetterboxFit.DEFAULT_ASPECT
        private set

    /** 本地缩放倍数，恒在 [minScale]×[maxScale] 内。 */
    var scale: Double = 1.0
        private set

    // 缩放锚点：在**归一化内容坐标**（0..1）里保持不动的那一点。
    // 存归一化坐标而不是控件像素，才能让视频与采集板这两个不同尺寸的控件共用同一状态。
    private var anchorU = 0.5
    private var anchorV = 0.5

    /** 是否处于缩放状态（放大或缩小），UI 据此显示复位入口。 */
    val isZoomed: Boolean get() = abs(scale - 1.0) > SCALE_EPSILON

    /**
     * 更新远端分辨率。
     *
     * 刻意**不**重置缩放：被控端换分辨率时用户的缩放意图依然有效，清掉会像画面自己跳了一下。
     * 锚点是归一化坐标，换分辨率后仍指向同一处内容。
     */
    fun setRemoteSize(width: Int?, height: Int?) {
        aspectRatio = LetterboxFit.aspectRatioOf(width, height)
    }

    /** 给定可视区尺寸，算出**含缩放后**的内容矩形。 */
    fun fit(boxWidth: Double, boxHeight: Double): LetterboxFit {
        val base = LetterboxFit.contain(boxWidth, boxHeight, aspectRatio)
        if (!isZoomed || base.isEmpty) return base
        return LetterboxFit(
            contentWidth = base.contentWidth * scale,
            contentHeight = base.contentHeight * scale,
            // 反解偏移：让归一化点 (anchorU, anchorV) 在缩放前后落在同一个控件像素上。
            // 不夹内容边界是刻意的——夹边界会把锚点推走，而「锚点不漂移」正是验收口径。
            offsetX = base.offsetX + anchorU * base.contentWidth * (1.0 - scale),
            offsetY = base.offsetY + anchorV * base.contentHeight * (1.0 - scale),
        )
    }

    /**
     * 以可视区内的 [focusX]×[focusY] 为中心缩放 [factor] 倍。
     *
     * 返回 true 表示几何真的变了（调用方据此重排画面）。倍数被夹在 [minScale]×[maxScale]；
     * 夹住时锚点仍按**夹住后的实际倍数**重算，所以「捏到顶再往回捏」不会跳。
     */
    fun applyPinch(
        boxWidth: Double,
        boxHeight: Double,
        focusX: Double,
        focusY: Double,
        factor: Double,
    ): Boolean {
        if (!factor.isFinite() || factor <= 0.0) return false
        val before = fit(boxWidth, boxHeight)
        if (before.isEmpty) return false
        val target = (scale * factor).coerceIn(minScale, maxScale)
        if (target == scale) return false
        // 手指下那一点在缩放**前**的归一化位置：缩放后必须还停在同一像素上。
        anchorU = ((focusX - before.offsetX) / before.contentWidth).coerceIn(0.0, 1.0)
        anchorV = ((focusY - before.offsetY) / before.contentHeight).coerceIn(0.0, 1.0)
        scale = target
        return true
    }

    /** 复位到 1.0x（居中、无缩放）。 */
    fun reset() {
        scale = 1.0
        anchorU = 0.5
        anchorV = 0.5
    }

    companion object {
        /** 下限 0.5x：再小就只是在放大黑边，看不清细节也点不准。 */
        const val MIN_SCALE: Double = 0.5

        /** 上限 4x：1080p 放大 4 倍后单像素已远大于屏幕像素，再放没有信息量。 */
        const val MAX_SCALE: Double = 4.0

        /** 浮点往返后 scale 很难恰好回到 1.0，判定「未缩放」留一点容差。 */
        const val SCALE_EPSILON: Double = 1e-6
    }
}
