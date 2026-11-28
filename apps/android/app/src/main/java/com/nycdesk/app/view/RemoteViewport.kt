package com.nycdesk.app.view

import kotlin.math.abs

/**
 * 远端画面在本端可视区里的几何状态：宽高比 + 本地缩放 + 缩放锚点 + 平移。
 *
 * 为什么单独抽出来：视频 SurfaceView 与输入采集板是两个尺寸不同的控件，却必须给出
 * **同一块**远端区域——否则「看见的」和「点到的」会对不上。把状态收成「归一化锚点 +
 * 缩放倍数 + 平移像素」之后，任意尺寸的控件都能各自算出自己的内容矩形（[fit]），
 * 而锚点在归一化空间里与控件尺寸无关。
 *
 * 纯数学、零 `android.*` 依赖：JVM 单测可以逐次捏合地驱动它，把「反复缩放会漂移」这种
 * 只能靠手感才发现的问题钉死。
 *
 * 状态只有三个自由度：（锚点 u, v）+ 缩放倍数 + 平移。内容矩形恒为
 *
 *   offset = anchor × base × (1 - scale) + pan
 *   size   = base × scale
 *
 * `anchor = 0.5`、`pan = 0`、`scale = 1` 三者同时成立时 offset = 0、size = base，
 * 与 [LetterboxFit.contain] 逐位一致 —— 这是三端坐标一致性夹具要求的不动点。
 *
 * [applyPinch] 只负责定 anchor（让手指下那一点在缩放前后落在同一像素）；
 * [applyPan] 只负责挪 pan（1:1 跟手）。两个方法各管一个自由度，互不反解，
 * 就不会出现「捏合改完锚点、拖动又去改锚点」这种此消彼长的手感跳变。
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

    /**
     * 平移量（控件像素）：内容左上角相对「锚点基准位」的偏移。
     *
     * 为什么基准取锚点基准位而不是屏幕居中：拖动时锚点与倍数都不变，基准就固定不动，
     * 偏移量与手指位移严格 1:1。若拿屏幕居中当基准，居中位置本身随倍数变化，
     * 拖动与缩放会互相渗进对方的结果里。
     */
    private var panX = 0.0
    private var panY = 0.0

    /**
     * 橡皮筋位移（控件像素，**只影响显示**）：拖到边界继续拖时最多让出
     * [MAX_OVERSCROLL_DP]×density，松手后用约 150ms 弹回。
     *
     * 为什么不改几何状态：用户的拖动意图已经到边界了，把它记进 pan 里会出现
     * 「往回拖一小段画面先不动」的假死；夹取逻辑（[clampedPan]）也不该被一次性视觉反馈污染。
     * 所以它只加在 [fit] 的输出上，[panOffsetX]/[panOffsetY] 保持不变。
     */
    private var overscrollX = 0.0
    private var overscrollY = 0.0

    /**
     * 是否处于**缩放**状态（倍数 ≠ 1），UI 据此显示复位入口。
     *
     * 刻意把「平移过」排除在外：这个属性是输入路由的判据 —— 单指拖动是**挪视口**还是
     * **移远端光标**，只能按缩放状态分。缩回 1x 后画面已经完整可见，拖动就该恢复成
     * 操作远端（那时确实没东西可拖），把它算成「还在缩放态」会让画面再也拖不动光标。
     * 想只问「有没有偏离居中」，用 [isPanned]，复位入口也按那个显示。
     */
    val isZoomed: Boolean get() = abs(scale - 1.0) > SCALE_EPSILON

    /**
     * 放大到「值得用双指平移」的程度了吗（5% 带宽）。
     *
     * 为什么不能直接用 [isZoomed]（1e-6 容差）当输入路由的判据：手指落地的一次抖动就可能
     * 把倍数带到 1.004x —— 视觉上看不出来（界面读数按 %.1f 显示还是 1.0x），但 [isZoomed] 为真，
     * 于是之后**所有**双指拖动都被路由成平移视口；而 1.004x 几乎没有可挪的余量，
     * 表现就是「双指怎么划都不动，一个包都不发」（2026-11-28 真机实测复现）。
     * 5% 以内没有可看的东西，按 1x 处理才符合用户感知：那时双指就该滚页面。
     */
    val isPannable: Boolean get() = abs(scale - 1.0) > PAN_SCALE_BAND

    /** 平移量（控件像素）：验收脚本拿它证明「边界上继续拖不改几何」。 */
    val panOffsetX: Double get() = panX
    val panOffsetY: Double get() = panY

    /**
     * 当前倍数下两轴各自的可拖动余量（控件像素）：`panX ∈ [-slackX, +slackX]`。
     *
     * 为什么要把它暴露出来：余量为 0 的轴「怎么推都不动」，这是几何事实而不是手势失灵 ——
     * 边缘跟随的验收判据、日志与单测都必须能读到这个数，否则「推不动」只能靠猜。
     */
    fun panSlack(boxWidth: Double, boxHeight: Double): Pair<Double, Double> {
        val base = LetterboxFit.contain(boxWidth, boxHeight, aspectRatio)
        if (base.isEmpty) return 0.0 to 0.0
        val width = base.contentWidth * scale
        val height = base.contentHeight * scale
        val sx = if (width <= boxWidth) 0.0 else horizontalSlack(boxWidth, width)
        val sy = if (height <= boxHeight) 0.0 else verticalSlack(boxHeight, height)
        return sx to sy
    }

    /** 当前的橡皮筋显示位移（控件像素）。 */
    val overscrollDisplayX: Double get() = overscrollX
    val overscrollDisplayY: Double get() = overscrollY

    /**
     * 画面是否偏离了居中位置（缩放或平移过）。
     *
     * 与 [isZoomed] 分开：复位按钮的显示条件是这个（平移过也该能一键回中），
     * 而单指拖动该不该挪视口看的是 [isZoomed]。
     */
    val isPanned: Boolean get() = abs(panX) > PAN_EPSILON || abs(panY) > PAN_EPSILON || isZoomed

    /**
     * 更新远端分辨率。
     *
     * 刻意**不**重置缩放：被控端换分辨率时用户的缩放意图依然有效，清掉会像画面自己跳了一下。
     * 锚点是归一化坐标，换分辨率后仍指向同一处内容。
     */
    fun setRemoteSize(width: Int?, height: Int?) {
        aspectRatio = LetterboxFit.aspectRatioOf(width, height)
    }

    /**
     * 「100%」对应的缩放倍数：1 远端像素对 1 设备像素。
     *
     * 为什么不能用 1.0x 代替：1.0x 是**适应屏幕**（contain）的比例，1920 宽的远端画面
     * 在 1080 宽的屏上只有 0.5625 的比例。用户点「100%」要看的是原始像素密度，
     * 那个倍数 = 远端宽度 / 适应屏幕时内容的宽度。
     *
     * 远端尺寸未知（还没收到第一帧）时返回 null：宁可让按钮这一下什么都不做，
     * 也不要按 16:9 兜底算出一个错的密度。
     */
    fun scaleForActualSize(remoteWidth: Int?, boxWidth: Double, boxHeight: Double): Double? {
        if (remoteWidth == null || remoteWidth <= 0) return null
        val base = LetterboxFit.contain(boxWidth, boxHeight, aspectRatio)
        if (base.isEmpty || base.contentWidth <= 0.0) return null
        return (remoteWidth / base.contentWidth).coerceIn(minScale, maxScale)
    }

    /** 给定可视区尺寸，算出**含缩放与平移后**的内容矩形。 */
    fun fit(boxWidth: Double, boxHeight: Double): LetterboxFit {
        val base = LetterboxFit.contain(boxWidth, boxHeight, aspectRatio)
        if (base.isEmpty) return base
        val width = base.contentWidth * scale
        val height = base.contentHeight * scale
        val offsetX = clampOffsetX(boxWidth, width, base, panX)
        val offsetY = clampOffsetY(boxHeight, height, base, panY)
        // 橡皮筋只在这里生效：画面上跟着手指多走一段，松手弹回，几何状态一个字节都不动。
        return LetterboxFit(width, height, offsetX + overscrollX, offsetY + overscrollY)
    }

    /**
     * 锚点基准位（横向）：**不含**任何拖动偏移时，内容左边缘应该落的位置。
     *
     * 锚点在这里只当「缩放中心」用，它在可动区间里的位置按倍数线性插值：
     *   anchor = 0.5（居中）  → 基准 = (box - w) / 2   —— 与 contain 重合，夹紧两端对称
     *   anchor = 0（贴左）     → 基准 = 0               —— 左侧顶满，左侧余量 0
     *   anchor = 1（贴右）     → 基准 = box - w         —— 右侧顶满，右侧余量 0
     * 这条线必须穿过「居中」，否则 scale = 1 时 offset ≠ contain 的 offset，
     * 三端一致性夹具（coordinate_cases.json，0 容差）立刻红。
     */
    private fun anchorBaseX(base: LetterboxFit, boxWidth: Double): Double =
        centeredOffset(boxWidth, base.contentWidth) - anchorU * base.contentWidth * (scale - 1.0)

    /** 锚点基准位（纵向），与 [anchorBaseX] 同构。 */
    private fun anchorBaseY(base: LetterboxFit, boxHeight: Double): Double =
        centeredOffset(boxHeight, base.contentHeight) - anchorV * base.contentHeight * (scale - 1.0)

    /**
     * 指定尺寸在视口里的**居中**原点。
     *
     * 不能借用已算好的 [LetterboxFit] 的 offset 代而表之：contain 在「可视区更高」那一支
     * 给的是 offsetY，offsetX 恒为 0；反过来也一样。拿单一轴的 offset 当「居中基准」，
     * 换一个宽高比就会静默变成 0 —— 这个错曾经真实出现过（横向原点全被算成 0）。
     */
    private fun centeredOffset(box: Double, content: Double): Double = (box - content) / 2.0

    /**
     * 横向可拖动余量：内容溢出可视区时才为正。
     *
     * 夹紧区间两端由锚点决定 —— 中心锚点两侧对称，靠边的锚点就只有一侧有余量。
     */
    private fun horizontalSlack(boxWidth: Double, width: Double): Double {
        val towardsLeft = anchorU * width - anchorU * boxWidth
        val towardsRight = (1.0 - anchorU) * width - (1.0 - anchorU) * boxWidth
        return minOf(towardsLeft, towardsRight).coerceAtLeast(0.0)
    }

    /** 纵向可拖动余量，与 [horizontalSlack] 同构。 */
    private fun verticalSlack(boxHeight: Double, height: Double): Double {
        val towardsTop = anchorV * height - anchorV * boxHeight
        val towardsBottom = (1.0 - anchorV) * height - (1.0 - anchorV) * boxHeight
        return minOf(towardsTop, towardsBottom).coerceAtLeast(0.0)
    }

    /**
     * 横向偏移的钳制。
     *
     * 分两段，与 `coordinate_cases.json` 的 `spec.derive` 同口径：
     *
     * * 内容**不大于**视口（没得拖）：直接取 `contain` 的居中位。任何偏离都会在画面边
     *   露出背景色，看起来像缺了一块。1x 必须落在这一支 —— 夹具在 1x 上带 0 容差。
     * * 内容**大于**视口（拖得动）：允许内容边缘离开视口边缘到多出「锚点保留在视口
     *   内的最大位移」。也就是保证锚点那一点始终可见：从把锚点推到视口最左，到推到
     *   最右，都是合法位置。此时 pan 的取值区间左下界、右下界另一端，宽度正是
     *   [horizontalSlack]。
     *
     * 为什么第二段不夹到「边缘齐平」：捏合时锚点所在的那个归一化点被要求**绝对不动**，
     * 而它未必正好落在能贴齐的位置上。夹到贴齐就只剩「手指标不漂移」与「不许露黑边」
     * 二选一，二者不可同时满足。手感优先 —— 手指下那一点不动，是放大缩放的生死线。
     * 代价是极限情况下会露出一点内容边缘之外的黑，比“点偏了”可接受得多。
     */
    private fun clampOffsetX(boxWidth: Double, width: Double, base: LetterboxFit, pan: Double): Double {
        val centered = (boxWidth - width) / 2.0
        if (width <= boxWidth) return centered
        val slack = horizontalSlack(boxWidth, width)
        return anchorBaseX(base, boxWidth) + clampedPan(pan, slack)
    }

    /** 纵向偏移的钳制，与 [clampOffsetX] 同构。 */
    private fun clampOffsetY(boxHeight: Double, height: Double, base: LetterboxFit, pan: Double): Double {
        val centered = (boxHeight - height) / 2.0
        if (height <= boxHeight) return centered
        val slack = verticalSlack(boxHeight, height)
        return anchorBaseY(base, boxHeight) + clampedPan(pan, slack)
    }

    /**
     * 把平移量夹到该轴的合法余量里。
     *
     * 注意这里**只夹显示、不改 panX/panY 状态**：该轴暂时没有余量时，用户的拖动意图
     * 仍旧留在状态里，等放大到这一轴有了余量就立刻生效，手指不必重新拖一遍。
     * 反过来若在这里就把状态清零，会出现「上下方向已经放大了却还是拖不动，
     * 得先拖左右再拖上下」的怪相 —— 那正是真机反馈里「放大了拖不动画面」的一种成因。
     */
    private fun clampedPan(pan: Double, slack: Double): Double {
        if (!pan.isFinite()) return 0.0
        return pan.coerceIn(-slack, slack)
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
        // 捏合与橡皮筋是两回事：开始缩放就把那条一次性的视觉位移收掉。
        overscrollX = 0.0
        overscrollY = 0.0
        // 注意：**不清**平移。pan 是用户拖出来的位移，捏合不应把它抹掉；
        // 而锚点本身也只表达「这一点不动」，不携带位移量。两者互不干涉，各管一个自由度。
        val before = fit(boxWidth, boxHeight)
        if (before.isEmpty) return false
        val target = (scale * factor).coerceIn(minScale, maxScale)
        if (target == scale) return false

        // 手指下那一点在缩放**前**的归一化位置（夹到 0..1：黑边里的点对应画面边缘）。
        // 必须在改 scale 之前算，否则 before 已经是缩放后的矩形，u/v 会算成新位置。
        val u = ((focusX - before.offsetX) / before.contentWidth).coerceIn(0.0, 1.0)
        val v = ((focusY - before.offsetY) / before.contentHeight).coerceIn(0.0, 1.0)
        // 顺序要紧：先把倍数落定，再按新倍数求一次性摆位。摆位的反解式要用**新**倍数。
        scale = target
        anchorU = u
        anchorV = v
        return true
    }

    /**
     * 平移画面 [dxPx]×[dyPx]（控件像素，屏幕坐标系口径：正 = 手指往右/往下）。
     *
     * 返回 true 表示平移量真的变了（已夹到边界时连续拖动返回 false，调用方据此省掉重排）。
     *
     * 方向：**内容跟着手指走** —— 手指往右，画面往右；手指往下，画面往下。这正是用户对
     * 「拖一块图」的直觉，也与 1x 时双指滚动的手感一致（滚轮正 delta = 内容下移 = 跟手），
     * 两条路不该有相反的方向。旧实现写的是 `pan - 位移`（当时按「拖动露出另一侧」的
     * 滚动条直觉推的），真机上表现就是「双指往右拖，画面往左跑」——用户 2026-11-28 报的
     * 「左右方向反了」。当时 `RemoteViewportTest` 里一条平移用例都没有，所以这个反向
     * 从改造那天起就没被任何断言盯住；现在由 `右拖画面往右走` / `下拖画面往下走` 钉死。
     *
     * 夹的是**目标**而不是**增量**：先把「加上位移后想去的位置」算出来再夹，用夹紧后的
     * 结果反解平移量，因此在边界上继续拖不会累计出一个假的平移量（否则往回拖时画面会先不动一段）。
     */
    fun applyPan(
        boxWidth: Double,
        boxHeight: Double,
        dxPx: Double,
        dyPx: Double,
        maxOverscrollPx: Double = 0.0,
    ): Boolean {
        if (!dxPx.isFinite() || !dyPx.isFinite()) return false
        if (dxPx == 0.0 && dyPx == 0.0) return false
        if (!isZoomed) return false
        val base = LetterboxFit.contain(boxWidth, boxHeight, aspectRatio)
        if (base.isEmpty) return false
        val width = base.contentWidth * scale
        val height = base.contentHeight * scale

        // 夹到合法区间，再换算回「相对基准位的偏移」。夹的是目标值而非增量，
        // 所以撞到边界后继续拖不会在状态里累计出一个假的偏移量。
        val targetX = clampOffsetX(boxWidth, width, base, panX + dxPx)
        val targetY = clampOffsetY(boxHeight, height, base, panY + dyPx)
        val nextX = targetX - clampOffsetX(boxWidth, width, base, 0.0)
        val nextY = targetY - clampOffsetY(boxHeight, height, base, 0.0)
        val consumedX = nextX - panX
        val consumedY = nextY - panY
        panX = nextX
        panY = nextY
        // 被边界吃掉的那部分位移按 1/3 折进「显示用」橡皮筋：手指继续拖还能看见一点反馈，
        // 说明「到边了」；但最多 [maxOverscrollPx]（24dp），再多就成能拽出黑边了。
        var rubberMoved = false
        if (maxOverscrollPx > 0.0) {
            val wantX = (overscrollX + (dxPx - consumedX) / 3.0)
                .coerceIn(-maxOverscrollPx, maxOverscrollPx)
            val wantY = (overscrollY + (dyPx - consumedY) / 3.0)
                .coerceIn(-maxOverscrollPx, maxOverscrollPx)
            rubberMoved = abs(wantX - overscrollX) >= PAN_EPSILON ||
                abs(wantY - overscrollY) >= PAN_EPSILON
            overscrollX = wantX
            overscrollY = wantY
        }
        val geometryMoved = consumedX != 0.0 || consumedY != 0.0
        return geometryMoved || rubberMoved
    }

    /**
     * 橡皮筋回弹一步：按 [fraction]（0..1）把显示位移往 0 收，返回「是否还没归零」。
     *
     * 由宿主按帧驱动（约 150ms 收完）：几何状态完全不知道这条动画存在。
     */
    /** 是否还挂着橡皮筋位移（松手后要不要启动回弹，就看这一条）。 */
    val hasOverscroll: Boolean
        get() = overscrollX != 0.0 || overscrollY != 0.0

    fun settleOverscroll(fraction: Double): Boolean {
        val keep = 1.0 - fraction.coerceIn(0.0, 1.0)
        overscrollX *= keep
        overscrollY *= keep
        // 亚像素就算收干净：按 PAN_EPSILON（1e-6）判会多转三十多帧，回弹尾巴拖得肉眼可见。
        if (abs(overscrollX) < SUBPIXEL) overscrollX = 0.0
        if (abs(overscrollY) < SUBPIXEL) overscrollY = 0.0
        return overscrollX != 0.0 || overscrollY != 0.0
    }

    /** 复位到 1.0x（居中、无缩放、无平移）。 */
    fun reset() {
        overscrollX = 0.0
        overscrollY = 0.0
        scale = 1.0
        anchorU = 0.5
        anchorV = 0.5
        panX = 0.0
        panY = 0.0
    }

    companion object {
        /** 下限 0.5x：再小就只是在放大黑边，看不清细节也点不准。 */
        const val MIN_SCALE: Double = 0.5

        /** 上限 4x：1080p 放大 4 倍后单像素已远大于屏幕像素，再放没有信息量。 */
        const val MAX_SCALE: Double = 4.0

        /** 浮点往返后 scale 很难恰好回到 1.0，判定「未缩放」留一点容差。 */
        const val SCALE_EPSILON: Double = 1e-6

        /** 双指平移的起效带宽：5% 以内视为「没放大」，那时双指拖动该滚远端页面。 */
        const val PAN_SCALE_BAND: Double = 0.05

        /** 橡皮筋最大位移（dp）：超过 24dp 就像「画面被拽出来了」，不像弹性。 */
        const val MAX_OVERSCROLL_DP: Double = 24.0

        /** 回弹收尾阈值（控件像素）：小于半个像素就当已经回到原位。 */
        private const val SUBPIXEL: Double = 0.5

        /** 平移量小于该值视为 0（浮点残留）。 */
        const val PAN_EPSILON: Double = 1e-6
    }
}
