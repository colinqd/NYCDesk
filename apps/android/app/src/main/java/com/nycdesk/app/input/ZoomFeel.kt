package com.nycdesk.app.input

import kotlin.math.pow

/**
 * 放大态的缩放手感：双击之后**不抬手继续上下拖** = 连续缩放。
 *
 * 与双指捏合是两条独立的输入路径（捏合靠间距、这条路靠拖动距离），但交出去的语义相同：
 * `onZoom(锚点, 相对上一帧的倍数)`，于是 `RemoteViewport.applyPinch` 只认倍数，
 * 两条路共用同一套几何夹取（0.5x–4x）与锚点不动的不变量。
 *
 * 为什么用指数而不是线性：手感的定义是「拖过同样一段距离，倍数乘以同样的比例」——
 * 线性增量会让 1x→2x 要拖半天、3x→4x 一碰就过。指数映射下每一次「拖 250dp」
 * 都恰好乘/除 2，在任何倍数上手感一致。
 */
object ZoomFeel {
    /**
     * 拖多少 dp 让倍数翻一倍（250dp ≈ 竖屏 2400px 屏的 1/6 屏高）。
     *
     * 太小（<150dp）会让画面在一帧手抖里跳一个倍数档；太大（>400dp）则拖到屏幕边都没放大。
     */
    const val FULL_FACTOR_DRAG_DP: Float = 250f

    /**
     * 单帧拖动量 → 这一帧的倍数（纯函数）。
     *
     * [dyPx] 为正 = 手指向下（缩小），为负 = 向上（放大）；[pxPerDp] 由调用方用 density 给。
     * 逐帧连乘 = 2^(-总位移/250dp)，与帧率无关：掉帧时单帧步长大一点，结果一样。
     * 用 2 为底而不是 e：这样「拖满 250dp」恰好翻一倍，用户能预期的整数关系。
     */
    fun factorForDrag(dyPx: Float, pxPerDp: Float): Float {
        if (!dyPx.isFinite() || pxPerDp <= 0f) return 1f
        val factor = 2.0.pow((-dyPx / (FULL_FACTOR_DRAG_DP * pxPerDp)).toDouble()).toFloat()
        return if (factor.isFinite()) factor else 1f
    }
}
