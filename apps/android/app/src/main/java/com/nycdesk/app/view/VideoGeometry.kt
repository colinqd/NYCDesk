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

/** 渲染矩形 → 布局矩形（读数/自查用；两个类型都表示「这一帧画在哪儿」，只是用途不同）。 */
fun RenderRect.asLetterboxFit(): LetterboxFit = LetterboxFit(width, height, left, top)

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
     * 桌面宽高比：**被控端声明的桌面尺寸优先**，帧像素只在没有声明时兜底。
     *
     * 为什么不永远用「帧 ÷ 裁剪窗口」（NYCD-149 的口径）：那个式子是
     * `帧宽高比 × source.h / source.w`，它把**帧自身的测量误差按 1:1 带进桌面**，而
     * `source` 与帧是两条消息（ack 与媒体帧），到达时刻不同。2026-12-05 第三次现场
     * （`画面 796×1080`、`裁剪 591,0 906×1080`）就是这个组合：帧 796 宽而 ack 说这一块
     * 是 906 宽，桌面比例被算成 1.56（真值 1.78），于是裁剪槽位画成 853×1157 而不是
     * 853×1017，落点还偏到视口右外 —— 用户看到的就是「画面不全」。
     *
     * 声明的桌面尺寸是**一条消息里的两个数**（`source_width:source_height`），与裁剪多少
     * 无关，会话内恒定；NYCD-151 之后它报的是采集源（桌面）而不是交付帧。所以它更稳。
     * 两者不一致这件事本身要被记下来（见 [cropDrift]），但**不许**让它改写桌面的形状。
     */
    fun desktopAspectFor(
        declaredWidth: Int?,
        declaredHeight: Int?,
        frameWidth: Int?,
        frameHeight: Int?,
        source: SourceRect,
    ): Double {
        // 整帧：帧就是桌面，帧的像素直接说了算（NYCD-149 的现场就是这一支 —— ack 把桌面
        // 说成主控端自己的渲染区尺寸，帧一到就当场失效）。
        if (source.isFull && isFrameSize(frameWidth, frameHeight)) {
            return frameAspect(frameWidth, frameHeight)
        }
        // 裁剪帧：帧只是一块，"桌面多大"要靠 `帧 ÷ 裁剪窗口` 反推，而这个式子把帧与 ack
        // 两条独立消息的误差乘在一起（NYCD-152 现场：796 宽的帧 vs 906 宽的裁剪块 → 桌面
        // 被算成 1.56）。声明的桌面尺寸是一条消息里的两个数、会话内恒定，所以这一支用它。
        if (declaredWidth != null && declaredHeight != null && declaredWidth > 0 && declaredHeight > 0) {
            return declaredWidth.toDouble() / declaredHeight.toDouble()
        }
        return desktopAspect(frameWidth, frameHeight, source)
    }

    /**
     * 「这一帧的像素形状」与「它覆盖的那块桌面」偏差多少（相对值，0 = 一致）。
     *
     * 它不是变形指标（变形由 [frameRect] 挡住），而是**上游不一致**的指标：帧 796×1080
     * 覆盖一块 906×1080 的桌面矩形，两者的宽高比差 13.8%，说明 ack 描述的不是这帧、
     * 或者解码器报的不是这帧 —— 无论哪种，都是日志里必须出现的事实，不是可以静默吞掉的。
     */
    fun cropDrift(
        frameWidth: Int?,
        frameHeight: Int?,
        source: SourceRect,
        desktopAspect: Double,
    ): Double {
        if (!isFrameSize(frameWidth, frameHeight)) return Double.NaN
        if (!(desktopAspect > 0.0) || !desktopAspect.isFinite()) return Double.NaN
        if (!(source.width > 0.0) || !(source.height > 0.0)) return Double.NaN
        val slotAspect = desktopAspect * source.width / source.height
        if (!(slotAspect > 0.0)) return Double.NaN
        return abs(frameAspect(frameWidth, frameHeight) / slotAspect - 1.0)
    }

    /**
     * 一次「交给渲染器的矩形」的自查结论。
     *
     * [ok] 只回答一件事：这个矩形能不能直接用。**帧与裁剪窗口不一致（[cropMismatch]）
     * 不算**，因为那不是矩形的错 —— 矩形已经按帧锁住了（见 [frameRect]），错的是上游那条
     * 消息；它该被记下来（宿主/解码器要查），但不该再改一遍画面。
     */
    data class GeomAudit(
        val ok: Boolean,
        val reason: String,
        val detail: String,
        val cropMismatch: Boolean,
        val cageDetail: String,
    )

    /** 帧宽高比偏差的硬阈值：比它大的偏差只能来自几何错误，不可能是像素栅格（NYCD-152）。 */
    const val ASPECT_EPSILON: Double = 1e-6

    /**
     * 运行期几何自查：拿「算出来的矩形」「真正交给渲染器的矩形」「这一帧的像素」三者互相比。
     *
     * 为什么必须有它（第三次复报）：三次修法都在改**输入**（哪个字段当形状），没有人检查
     * **输出**（真正设到 SurfaceView 上的宽高）与帧是不是同一件事。于是"读数自洽、画面不全"
     * 可以连续活过三轮。判据三条：
     *   * 算出来的矩形必须与帧等比（1e-6）—— [frameRect] 的护栏没被绕过；
     *   * 真正交给渲染器的矩形必须就是算出来的那一个（±1px 取整）—— 没有第三方覆盖它；
     *   * `scale ≤ 1` 时矩形不许超出视口 —— 没放大却看不见全部，只能是几何错了。
     * [cageDetail] 按帧锁形的矩形：`ok = false` 时调用方必须改用它（不是静默接受错的）。
     */
    fun audit(
        computed: RenderRect,
        applied: RenderRect,
        frameWidth: Int?,
        frameHeight: Int?,
        viewportWidth: Double,
        viewportHeight: Double,
        scale: Double,
        usedDesktopAspect: Double,
        ackDesktopAspect: Double?,
        source: SourceRect,
    ): GeomAudit {
        val cage = if (computed.isEmpty) computed else frameLocked(computed, frameWidth, frameHeight)
        val cageRect = "cage=${fmt(cage.width)}x${fmt(cage.height)}"
        if (computed.isEmpty) {
            return GeomAudit(true, "", "empty", false, cageRect)
        }
        val cropMismatchDrift = cropDrift(frameWidth, frameHeight, source, usedDesktopAspect)
        val cropBad = !cropMismatchDrift.isNaN() && cropMismatchDrift > ASPECT_EPSILON
        val cageDetail = if (cropBad) {
            "$cageRect src=${pct(source.width, false)}x${pct(source.height, false)} " +
                "crop_drift=${pct(cropMismatchDrift, true)}"
        } else {
            cageRect
        }
        val detailBase = "frame=$frameWidth x $frameHeight view=${fmt(viewportWidth)}x${fmt(viewportHeight)} " +
            "scale=${fmt(scale)} src=${fmt(source.left)},${fmt(source.top)},${fmt(source.width)},${fmt(source.height)} " +
            "desktop=${fmt(usedDesktopAspect)}"
        fun detail(extra: String) = "$detailBase $extra"

        val computedDrift = aspectDrift(computed.asLetterboxFit(), frameWidth, frameHeight)
        if (!computedDrift.isNaN() && computedDrift > ASPECT_EPSILON) {
            return GeomAudit(
                false, "aspect", detail("draw=${fmt(computed.width)}x${fmt(computed.height)} drift=${pct(computedDrift)}"),
                cropBad, cageDetail,
            )
        }
        val override = abs(applied.left - computed.left) > 1.0 || abs(applied.top - computed.top) > 1.0 ||
            abs(applied.width - computed.width) > 1.0 || abs(applied.height - computed.height) > 1.0
        if (override) {
            return GeomAudit(
                false, "override",
                detail("draw=${fmt(computed.width)}x${fmt(computed.height)}@${fmt(computed.left)},${fmt(computed.top)} " +
                    "applied=${fmt(applied.width)}x${fmt(applied.height)}@${fmt(applied.left)},${fmt(applied.top)}"),
                cropBad, cageDetail,
            )
        }
        // 上屏矩形是取整后的整数：半个像素的量化误差是像素栅格的事实，不是变形。
        val appliedDrift = aspectDrift(applied.asLetterboxFit(), frameWidth, frameHeight)
        val roundingBound = 0.5 / maxOf(applied.width, 1.0) + 0.5 / maxOf(applied.height, 1.0)
        if (!appliedDrift.isNaN() && appliedDrift > roundingBound + ASPECT_EPSILON) {
            return GeomAudit(
                false, "aspect",
                detail("draw=${fmt(applied.width)}x${fmt(applied.height)} drift=${pct(appliedDrift)} " +
                    "bound=${pct(roundingBound)}"),
                cropBad, cageDetail,
            )
        }
        val zoom = if (scale.isFinite() && scale > 0.0) scale else 1.0
        val outside = zoom <= 1.0 + ASPECT_EPSILON &&
            (applied.width > viewportWidth + 1.0 || applied.height > viewportHeight + 1.0 ||
                applied.left < -1.0 || applied.top < -1.0 ||
                applied.left + applied.width > viewportWidth + 1.0 ||
                applied.top + applied.height > viewportHeight + 1.0)
        if (outside) {
            return GeomAudit(
                false, "outside",
                detail("draw=${fmt(applied.width)}x${fmt(applied.height)}@${fmt(applied.left)},${fmt(applied.top)}"),
                cropBad, cageDetail,
            )
        }
        if (ackDesktopAspect != null && ackDesktopAspect > 0.0 && usedDesktopAspect > 0.0) {
            val desktopDrift = abs(usedDesktopAspect / ackDesktopAspect - 1.0)
            if (desktopDrift > ASPECT_TOLERANCE) {
                return GeomAudit(
                    false, "desktop",
                    detail("used=${fmt(usedDesktopAspect)} ack=${fmt(ackDesktopAspect)} drift=${pct(desktopDrift)}"),
                    cropBad, cageDetail,
                )
            }
        }
        return GeomAudit(true, "", "", cropBad, cageDetail)
    }

    /**
     * 把矩形锁回帧的宽高比（保持中心，缩掉多出来的那一轴）。
     *
     * 只在 [audit] 判不通过时用：宁可两边各多一条几像素的黑边，也不许把一个已经知道
     * 不等比的矩形交给渲染器 —— 用户看到的是唯一的判据。
     */
    fun frameLocked(rect: RenderRect, frameWidth: Int?, frameHeight: Int?): RenderRect {
        if (rect.isEmpty || !isFrameSize(frameWidth, frameHeight)) return rect
        val aspect = frameAspect(frameWidth, frameHeight)
        val current = rect.width / rect.height
        if (!current.isFinite() || current <= 0.0) return rect
        if (abs(current - aspect) <= ASPECT_EPSILON) return rect
        return if (current > aspect) {
            val width = rect.height * aspect
            rect.copy(left = rect.left + (rect.width - width) / 2.0, width = width)
        } else {
            val height = rect.width / aspect
            rect.copy(top = rect.top + (rect.height - height) / 2.0, height = height)
        }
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

    /** 日志里的尺寸：整数原样、带小数的保留一位（读数要与现场念出来的一致）。 */
    private fun fmt(value: Double): String =
        if (!value.isFinite()) "nan"
        else if (abs(value - value.roundToInt()) < 1e-9) value.roundToInt().toString()
        else String.format(java.util.Locale.US, "%.1f", value)

    /** 日志里的比例：默认表示「比例值」（乘 100 才是百分数），[asPercent] 时直接给百分数。 */
    private fun pct(value: Double, asPercent: Boolean = false): String =
        if (!value.isFinite()) "nan"
        else String.format(java.util.Locale.US, "%.2f", if (asPercent) value * 100.0 else value)

    private const val SUBPIXEL = 0.5
}
