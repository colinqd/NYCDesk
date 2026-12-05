package com.nycdesk.app.view

import kotlin.math.abs
import kotlin.math.roundToInt

/**
 * 一帧画面在渲染区里的矩形（像素，相对渲染区左上角；放大后为负 = 溢出、由父容器裁掉）。
 */
data class RenderRect(
    val left: Double,
    val top: Double,
    val width: Double,
    val height: Double,
    /** 摆放后内容没铺满视口（左右或上下留了黑边）。 */
    val letterboxed: Boolean,
) {
    val isEmpty: Boolean get() = width <= 0.0 || height <= 0.0
}

/**
 * 画面几何的**唯一形状来源**：宽高比只认解码出来的帧像素。
 *
 * 为什么单独立一个纯函数（NYCD-149，2026-12-05 真机「画面被横向拉宽」）：
 * 改前宽高比取自 `session.viewport_ack` 声明的桌面尺寸（NYCD-102 起的口径），而那是一个
 * **线上字段**——被控端把它填成了这一帧的交付尺寸（`908×932`，正是主控端自己的渲染区），
 * 于是 1216×738 的帧被 contain 进一个 908:932 的矩形，读数写着
 * `整帧 908×932 → 908×932`，画面横向拉宽 40.9%。帧的像素尺寸是手里唯一**不可能说谎**的事实
 * （它就在解码器输出里），桌面多大、裁了哪一块都可以说错，唯独不能说错这一帧长什么样。
 *
 * 三条口径：
 *   * [fit]：整帧摆放。contain(视口, 帧宽高比) × 倍率 + 偏移，只许等比。
 *   * [frameRect]：裁剪帧摆放。桌面矩形 × `source` 得到槽位，出口再按帧宽高比核一次，
 *     所以「ack 把桌面说成别的形状」最多让槽位偏一点，不可能把画面拉变形。
 *   * [desktopAspect]：桌面宽高比由**帧像素 + 它覆盖的桌面矩形**反推
 *     （`帧宽高比 ÷ source 宽高比`，整帧时就是帧的宽高比）。这是 `RemoteViewport` 的基准，
 *     保证 [frameRect] 的稳态是恒等变换（不抖动）。
 *
 * 零 `android.*` 依赖：几何是纯数学，JVM 单测能穷举视口/倍率/帧尺寸。
 */
object VideoGeometry {

    /**
     * 帧与渲染矩形的宽高比允许差多少（相对）。
     *
     * 不是「容许一点变形」，而是编码端的**偶数对齐**：被控端的输出宽高各自 &~1
     * （H.264 4:2:0 要求偶数边长），900 像素量级的尺寸上最多差 1/900 ≈ 0.11%。
     * 容忍带以内保留槽位（画面不抖），带以外一律按帧重摆 —— 那时差的就不是量化误差了。
     */
    const val ASPECT_TOLERANCE: Double = 3e-3

    /**
     * 这一对帧尺寸能当形状事实用吗（解码器报过、且是正数）。
     *
     * 只在这里判一次：三个出口（宽高比、桌面反推、绘制矩形）与 `RemoteViewport` 的尺寸口径
     * 若各写一份 `null || <= 0`，加的每一条边界都只覆盖到抄它的那几处。
     */
    fun isFrameSize(frameWidth: Int?, frameHeight: Int?): Boolean =
        frameWidth != null && frameHeight != null && frameWidth > 0 && frameHeight > 0

    /** 帧的宽高比（宽/高）。缺失或非法时退回 16:9：猜错只影响黑边宽窄，不影响等比。 */
    fun frameAspect(frameWidth: Int?, frameHeight: Int?): Double {
        if (!isFrameSize(frameWidth, frameHeight)) return LetterboxFit.DEFAULT_ASPECT
        return frameWidth!!.toDouble() / frameHeight!!.toDouble()
    }

    /**
     * 桌面宽高比：帧的宽高比 ÷ 这一帧覆盖的桌面矩形宽高比。
     *
     * 整帧时 `source = FULL`，结果就是帧的宽高比；裁剪帧时反推出桌面 —— 两条路都不读
     * ack 声明的桌面尺寸。退化输入（source 为空/负数）回帧的宽高比。
     */
    fun desktopAspect(frameWidth: Int?, frameHeight: Int?, source: SourceRect): Double {
        val frame = frameAspect(frameWidth, frameHeight)
        if (!source.width.isFinite() || !source.height.isFinite() ||
            source.width <= 0.0 || source.height <= 0.0
        ) {
            return frame
        }
        return frame * source.height / source.width
    }

    /**
     * 整帧摆放：帧在 [viewportWidth] × [viewportHeight] 里的渲染矩形。
     *
     * [scale] 是用户的缩放倍率（1.0 = 适应窗口），[panX]/[panY] 相对居中位的偏移（像素）。
     * 偏移**只沿放不下的轴**生效：内容比视口小的那一轴恒居中（与 [RemoteViewport] 的钳制
     * 同口径 —— 那一轴没有可挪的地面，跟着手指走只会让画面从手指下面滑走）。
     */
    fun fit(
        frameWidth: Int?,
        frameHeight: Int?,
        viewportWidth: Double,
        viewportHeight: Double,
        scale: Double = 1.0,
        panX: Double = 0.0,
        panY: Double = 0.0,
    ): RenderRect {
        val base = LetterboxFit.contain(
            viewportWidth, viewportHeight, frameAspect(frameWidth, frameHeight),
        )
        if (base.isEmpty) return RenderRect(0.0, 0.0, 0.0, 0.0, false)
        val zoom = if (scale.isFinite() && scale > 0.0) scale else 1.0
        val width = base.contentWidth * zoom
        val height = base.contentHeight * zoom
        val left = axisOrigin(viewportWidth, width, if (panX.isFinite()) panX else 0.0)
        val top = axisOrigin(viewportHeight, height, if (panY.isFinite()) panY else 0.0)
        val letterboxed = width <= viewportWidth && height <= viewportHeight &&
            (width < viewportWidth - SUBPIXEL || height < viewportHeight - SUBPIXEL)
        return RenderRect(left, top, width, height, letterboxed)
    }

    /**
     * 把「桌面矩形 × source」得到的槽位收敛成「这一帧真正要画的矩形」。
     *
     * 稳态是**恒等变换**：`desktopAspect` 由帧反推时，槽位的宽高比恰好等于帧的宽高比，
     * 一分不动。只有两种时候会真的改：ack 把桌面/裁剪窗口说错了，或者帧刚换、ack 还没到
     * （`aspectRatio` 还是旧帧的）—— 那时宁可多一圈黑边、位置差几个像素，也不许出现变形。
     */
    fun frameRect(
        content: LetterboxFit,
        source: SourceRect,
        frameWidth: Int?,
        frameHeight: Int?,
    ): LetterboxFit {
        if (content.isEmpty) return content
        val slotWidth = content.contentWidth * source.width
        val slotHeight = content.contentHeight * source.height
        if (!slotWidth.isFinite() || !slotHeight.isFinite() || slotWidth <= 0.0 || slotHeight <= 0.0) {
            return LetterboxFit(0.0, 0.0, 0.0, 0.0, source)
        }
        val left = content.offsetX + source.left * content.contentWidth
        val top = content.offsetY + source.top * content.contentHeight
        if (!isFrameSize(frameWidth, frameHeight)) {
            return LetterboxFit(slotWidth, slotHeight, left, top, source)
        }
        val aspect = frameAspect(frameWidth, frameHeight)
        val wantHeight = slotWidth / aspect
        if (abs(wantHeight - slotHeight) <= slotHeight * ASPECT_TOLERANCE) {
            return LetterboxFit(slotWidth, slotHeight, left, top, source)
        }
        return if (wantHeight <= slotHeight) {
            // 槽位比帧「高」：左右顶满，上下留黑边。
            LetterboxFit(slotWidth, wantHeight, left, top + (slotHeight - wantHeight) / 2.0, source)
        } else {
            // 槽位比帧「宽」：上下顶满，左右留黑边。
            val width = slotHeight * aspect
            LetterboxFit(width, slotHeight, left + (slotWidth - width) / 2.0, top, source)
        }
    }

    /**
     * `SurfaceView` 的**缓冲**尺寸（像素）：解码器写的那块内存必须一直是帧像素。
     *
     * 为什么不能让它跟着图层矩形走（2026-12-05 真机「缩放/拖动就花屏」）：`SurfaceView` 没调
     * `setFixedSize` 时，缓冲几何**跟随视图尺寸** —— 而 [fit] 的矩形在每次缩放/拖动里都会变
     * （放大后甚至比视口还大，现场读数 `绘 947×1655`）。也就是说用户每挪一下画面，SurfaceView
     * 就换一次缓冲几何，而 `MediaCodec` 是在 `configure` 时按固定输出格式分配缓冲的：
     * 它没有被通知过尺寸变了，于是继续往一块形状已经变了的缓冲里写 —— 现场看到的是
     * 「同一段文字在不同位置反复出现」的撕裂与错位条带。
     *
     * 分开之后两者的职责才清楚：缓冲 = **这一帧**（只由解码器报的像素决定），图层矩形 =
     * **画多大**（缓存缩放/平移，由 SurfaceFlinger 整帧采样）。帧尺寸未知时没有形状可说，
     * 退回跟随视图 —— 那也是 `setFixedSize` 之前的默认行为，不会因为猜错而不显示。
     */
    fun surfaceBufferSize(
        frameWidth: Int?,
        frameHeight: Int?,
        viewWidth: Int,
        viewHeight: Int,
    ): Pair<Int, Int> =
        if (isFrameSize(frameWidth, frameHeight)) {
            frameWidth!! to frameHeight!!
        } else {
            viewWidth to viewHeight
        }

    /**
     * 渲染矩形相对帧宽高比的偏差（相对值，0 = 等比）。帧尺寸未知时返回 NaN。
     *
     * 读数与日志用它把「这一帧画得对不对」变成可读的一个数：现场验收只要看它是不是 0，
     * 不必再拿布局值自己算一遍。
     */
    fun aspectDrift(fit: LetterboxFit, frameWidth: Int?, frameHeight: Int?): Double {
        if (fit.contentWidth <= 0.0 || fit.contentHeight <= 0.0) return Double.NaN
        if (!isFrameSize(frameWidth, frameHeight)) return Double.NaN
        val want = frameAspect(frameWidth, frameHeight)
        return abs(fit.contentWidth / fit.contentHeight - want) / want
    }

    /** 桌面宽度（像素）：帧宽 ÷ 这一帧覆盖的桌面宽度比例。整帧时就是帧宽。 */
    fun desktopWidth(frameWidth: Int?, source: SourceRect): Int? {
        if (frameWidth == null || frameWidth <= 0) return null
        if (!source.width.isFinite() || source.width <= 0.0) return frameWidth
        return (frameWidth / source.width).roundToInt().takeIf { it > 0 }
    }

    /**
     * 一轴的位置：内容比视口小的时候**恒居中**（拖动推不动这一轴），溢出时以居中位为基准
     * 加减 [pan] 并夹在「两边都能推到位」的区间里。
     *
     * 居中位必须按**缩放后**的内容算：拿 contain 在 1x 时的 offset 当基准，放大之后
     * `offset` 会超过 `box - content`，被夹到边界 —— 表现是「放得下的一轴贴在边上不居中」
     * （2026-12-04 真机「缩放不是同比例进行」的同一类错误）。
     */
    private fun axisOrigin(box: Double, content: Double, pan: Double): Double {
        val centered = (box - content) / 2.0
        if (content <= box) return centered.coerceIn(0.0, box - content)
        val slack = (content - box) / 2.0
        return (centered + pan).coerceIn(centered - slack, centered + slack)
    }

    private const val SUBPIXEL = 0.5
}
