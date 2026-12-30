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
 * 状态只有三个自由度：（锚点 u, v）+ 缩放倍数 + 平移。**内容矩形是桌面，不是这一帧的像素**：
 *
 *   base   = contain(控件, 桌面宽高比)      ← 桌面的宽高比，与当前帧的像素尺寸无关
 *   offset = 居中位 + pan
 *   size   = base × scale
 *
 * `pan = 0`、`scale = 1` 时 offset = 居中位、size = base，
 * 与 [LetterboxFit.contain] 逐位一致 —— 这是三端坐标一致性夹具要求的不动点。
 *
 * 为什么基准必须是桌面而不是帧（2026-12-02 真机「放大后平移回缩」）：被控端按可视区
 * 裁剪之后（schema_rev 22），回来的帧只是桌面的一块，宽高比随裁剪窗口变。帧若进了基准，
 * 同一个 `scale` 乘在新的 contain 上就等于把画面「重新适应」一次 —— 用户放大到 2x、
 * 双指一平移（松手触发上报 → 裁剪 → ack），画面反而缩回 0.5x。桌面坐标 → 屏幕坐标的映射
 * 全部由本类给出，帧按 [source] 铺在对应的那一块上（见 [fit]）。
 *
 * 而**桌面宽高比取自哪一对数字**是另一件事（2026-12-05 真机「画面被横向拉宽」）：以前取
 * ack 声明的桌面尺寸，那是个线上字段，被控端把它填成这一帧的交付尺寸，于是 16:9 的帧被塞进
 * 一个接近方形的矩形。现在只由 [VideoGeometry.desktopAspect] 从帧像素反推（见 [setFrameSize]），
 * 并且 [fit] 的出口再用帧宽高比核一次 —— 桌面矩形说错，最多让画面位置偏一点，不会是变形。
 *
 * [applyPinch] 定 anchor（让手指下那一点在缩放前后落在同一像素），并把落点一次性
 * 换算成 pan；[applyPan] 只负责挪 pan（1:1 跟手）。两个方法各管一个自由度，互不反解，
 * 就不会出现「捏合改完锚点、拖动又去改锚点」这种此消彼长的手感跳变。
 */
class RemoteViewport(
    private val minScale: Double = MIN_SCALE,
    private val maxScale: Double = MAX_SCALE,
) {
    /**
     * 远端**桌面**宽高比（宽/高）；未知时按 16:9 兜底。
     *
     * 它由 [VideoGeometry.desktopAspect] 从**帧像素 + 这一帧覆盖的桌面矩形**反推，
     * 不读 `viewport_ack` 声明的桌面尺寸 —— 那一对数字是线上字段，2026-12-05 真机上它报成
     * 主控端自己的渲染区尺寸（`908×932`），于是 1216×738 的帧被塞进 908:932 的矩形、横向拉宽
     * 40.9%（NYCD-149）。帧的像素尺寸是链路上唯一不可能说谎的形状事实。
     *
     * 注意不是「当前帧的宽高比」：裁剪帧的宽高比随窗口变，直接拿它当基准会让 [scale] 的
     * 含义跟着窗口漂（NYCD-102）。两条要求的交点是「帧宽高比 ÷ 裁剪窗口宽高比 = 桌面宽高比」，
     * 整帧时自然退化成帧的宽高比。
     */
    var aspectRatio: Double = LetterboxFit.DEFAULT_ASPECT
        private set

    /** 远端桌面宽度（像素）；「100%」与可视区上报都要它。未知时 null。 */
    var remoteWidth: Int? = null
        private set

    /** 解码器报的**帧像素**尺寸（形状的唯一事实）；还没上屏过任何一帧时为 null。 */
    private var frameWidth: Int? = null
    private var frameHeight: Int? = null

    /** `viewport_ack` 声明的桌面尺寸：只当帧尺寸未知时的兜底，以及读数里的对照。 */
    private var declaredWidth: Int? = null
    private var declaredHeight: Int? = null

    /** 本地缩放倍数，恒在 [minScale]×[maxScale] 内。 */
    var scale: Double = 1.0
        private set

    // 缩放锚点：在**归一化内容坐标**（0..1）里保持不动的那一点。
    // 存归一化坐标而不是控件像素，才能让视频与采集板这两个不同尺寸的控件共用同一状态。
    private var anchorU = 0.5
    private var anchorV = 0.5

    /**
     * 平移量（控件像素）：内容相对**居中位**的偏移（`fit` 里 offset = 居中位 + pan）。
     *
     * 为什么基准取居中位而不是锚点基准位：可拖动余量必须只由「内容 − 控件」决定。
     * 基准若取锚点基准位，夹取区间就整体跟着锚点走，锚点偏一侧时另一侧的桌面永远够不到
     * （4x 横屏 anchorV≈0.926，纵向只有 36% 的内容可达）。锚点仍然决定捏合时哪一点不动，
     * 但那份位移在 [applyPinch] 里一次性写进 pan，之后拖动只动 pan。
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
     * 系统输入法（IME）避让状态（NYCD-481）：null = 键盘没弹，几何与改前逐位一致。
     *
     * 为什么记在这里而不是绘制层单独 `translationY`：触控落点、绝对落点、光标层、
     * 视频矩形、边缘跟随全部读 [fit]；上移量进同一处几何计算，就结构上不可能出现
     * 「画面上移了、点到的还是原位」。键盘动画逐帧更新 [liftPx]，收起时整块清掉（恒为 0）。
     */
    private var keyboard: KeyboardState? = null

    private data class KeyboardState(
        val boxWidth: Double,
        val fullHeight: Double,
        val visibleHeight: Double,
        val focusV: Double,
        val marginPx: Double,
        val fallback: Boolean,
        val liftPx: Double,
    )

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
     * 5% 以内没有可挪的余量，按 1x 处理才符合用户感知：此时 applyPan 直接返回 false，
     * 双指拖动无效果（不发包、不跳）。
     */
    val isPannable: Boolean get() = abs(scale - 1.0) > PAN_SCALE_BAND

    /** 平移量（控件像素）：相对**居中位**的偏移。验收脚本拿它证明「边界上继续拖不改几何」。 */
    val panOffsetX: Double get() = panX
    val panOffsetY: Double get() = panY

    /**
     * 当前倍数下两轴各自的可拖动余量（控件像素）：正常拖动时 `panX ∈ [-slackX, +slackX]`。
     *
     * 余量**只看溢出量**：`2 × slack + 控件尺寸 = 内容尺寸`，与缩放锚点无关。
     * 为什么要把它暴露出来：余量为 0 的轴「怎么推都不动」，这是几何事实而不是手势失灵 ——
     * 边缘跟随的验收判据、日志与单测都必须能读到这个数，否则「推不动」只能靠猜。
     */
    fun panSlack(boxWidth: Double, boxHeight: Double): Pair<Double, Double> {
        val boxH = effectiveBoxHeight(boxHeight)
        val base = LetterboxFit.contain(boxWidth, boxH, aspectRatio)
        if (base.isEmpty) return 0.0 to 0.0
        val width = base.contentWidth * scale
        val height = base.contentHeight * scale
        val sx = if (width <= boxWidth) 0.0 else horizontalSlack(boxWidth, width)
        val sy = if (height <= boxH) 0.0 else verticalSlack(boxH, height)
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

    /** 键盘避让当前是否生效（IME 可见）。 */
    val keyboardActive: Boolean get() = keyboard != null

    /** 当前画面上移量（控件像素，>= 0；键盘收起恒为 0）。 */
    val keyboardLiftPx: Double get() = keyboard?.liftPx ?: 0.0

    /** 键盘避让是否退回了「按可见区重新 fit」（整幅可见优先）。 */
    val keyboardFallback: Boolean get() = keyboard?.fallback ?: false

    /** 键盘上沿以上的可见高度（盒子坐标）；键盘收起时 null。 */
    val keyboardVisibleHeight: Double? get() = keyboard?.visibleHeight

    /** 键盘收起时的完整盒子高度（盒子坐标）；键盘收起时 null。 */
    val keyboardFullHeight: Double? get() = keyboard?.fullHeight

    /** 画面是否真的被键盘上移了（> 1e-6）。 */
    val isKeyboardLifted: Boolean get() = keyboardLiftPx > PAN_EPSILON

    /**
     * 设置/更新键盘避让（由 IME insets / 动画回调调用；纯几何，零 android 依赖）。
     *
     * [boxWidth] 是 stage/输入面的当前宽度；[fullHeight] 是键盘收起时的完整盒子高度；
     * [visibleHeight] 是键盘上沿以上的可见高度（都在同一个 stage 坐标系里）。键盘盖住
     * 盒子一半以上时退回「按可见区重新 fit」（整幅可见优先），否则保持缩放、按 [focusV]
     * 计算上移量并夹取。返回 true = fit 几何变了（调用方要重排画面并 reset planner）。
     *
     * 注意：上移量在这里按**当下**几何算一次就固定，不随之后的双指平移/捏合实时重算 ——
     * 否则纵向平移会被「把关注点钉在键盘上方」完全抵消（画面拖不动）。
     */
    fun setKeyboardLift(
        boxWidth: Double,
        fullHeight: Double,
        visibleHeight: Double,
        focusV: Double,
        marginPx: Double,
    ): Boolean {
        if (!boxWidth.isFinite() || boxWidth <= 0.0) return clearKeyboard()
        if (!fullHeight.isFinite() || fullHeight <= 0.0) return clearKeyboard()
        if (!visibleHeight.isFinite()) return clearKeyboard()
        val full = fullHeight
        val visible = visibleHeight.coerceIn(0.0, full)
        if (visible <= 0.0 || full - visible <= 0.0) return clearKeyboard()
        val v = if (focusV.isFinite()) focusV.coerceIn(0.0, 1.0) else 0.5
        val margin = if (marginPx.isFinite()) marginPx.coerceAtLeast(0.0) else 0.0
        val fallback = ImeLift.fallbackToVisibleFit(full, visible)
        val lift = if (fallback) 0.0 else computeLift(boxWidth, full, visible, v, margin)
        val next = KeyboardState(boxWidth, full, visible, v, margin, fallback, lift)
        val changed = next != keyboard
        keyboard = next
        return changed
    }

    /**
     * 键盘收起：上移量精确清零。
     *
     * 不是「只停动画」—— 残留偏移会让之后的鼠标/光标移动整体漂移（RustDesk #16650 的教训）。
     * 清掉整块状态后 [fit] 回到键盘弹出前的逐位结果。
     */
    fun clearKeyboard(): Boolean {
        if (keyboard == null) return false
        keyboard = null
        return true
    }

    /** fit 实际使用的盒子高度：键盘避让时可能是未缩矮的完整高度或退回后的可见高度。 */
    fun fitBoxHeight(boxHeight: Double): Double = effectiveBoxHeight(boxHeight)

    private fun effectiveBoxHeight(boxHeight: Double): Double {
        val kb = keyboard ?: return boxHeight
        return if (kb.fallback) kb.visibleHeight else kb.fullHeight
    }

    private fun computeLift(
        boxWidth: Double,
        fullHeight: Double,
        visibleHeight: Double,
        focusV: Double,
        marginPx: Double,
    ): Double {
        val base = LetterboxFit.contain(boxWidth, fullHeight, aspectRatio)
        if (base.isEmpty) return 0.0
        val height = base.contentHeight * scale
        if (!(height > 0.0)) return 0.0
        val top = clampOffsetY(fullHeight, height, base, panY)
        return ImeLift.liftPx(height, top, visibleHeight, focusV, marginPx)
    }

    /** 几何（缩放/平移/宽高比）变了之后按已存的键盘状态重算上移量（键盘没弹时无操作）。 */
    private fun recomputeKeyboardLift() {
        val kb = keyboard ?: return
        if (kb.fallback) return
        val next = computeLift(kb.boxWidth, kb.fullHeight, kb.visibleHeight, kb.focusV, kb.marginPx)
        if (next != kb.liftPx) keyboard = kb.copy(liftPx = next)
    }

    /**
     * 当前这一帧覆盖桌面上的哪一块（归一化）。默认整帧。
     *
     * 被控端按可视区裁剪（schema_rev 22）之后，帧不再是整块桌面 —— 触摸落点与
     * [visibleRect] 都必须经过这一层，否则"裁剪模式下的点击"会整体偏一段裁剪偏移。
     */
    var source: SourceRect = SourceRect.FULL
        private set

    /**
     * 有暂存、但还没有对应的帧上屏的几何（见 [offerFrame]）。
     *
     * 解码线程会读 [hasOfferedFrame] 决定「上屏前要不要先落地几何」，所以这个标志是
     * volatile；它只在主线程被写。
     */
    @Volatile
    var hasOfferedFrame: Boolean = false
        private set

    private var offeredFrame: OfferedFrame? = null

    private data class OfferedFrame(
        val source: SourceRect,
        val desktopWidth: Int?,
        val desktopHeight: Int?,
    )

    /**
     * 换帧的来源矩形。
     *
     * 刻意**不**重置缩放与平移：帧换了内容不代表用户的意图变了。重置的表现是
     * "每次手势结束画面都跳回居中"，而手势结束正是 ack 回来的时刻。
     */
    fun setSource(rect: SourceRect) {
        source = rect
        applySizeFacts()
    }

    /**
     * 一次 viewport_ack 的结论：**下一帧**会覆盖桌面的哪一块。
     *
     * ack 与它描述的那一帧是两条消息，到达时刻不同。所以这里只**暂存**，真正落地由
     * [commitOfferedFrame] 在那一帧正要上屏时调用 —— 否则旧帧会被按新矩形摆放，
     * 用户看到的是「画面突然缩成半屏又跳回来」（2026-12-02 真机，ACK 比首帧早到 1~3 帧）。
     *
     * 能改的只有两件事：帧覆盖哪一块、桌面多大。缩放倍数、锚点、平移一个字节都不动 ——
     * 裁剪帧的像素尺寸（`out_*`）刻意不进签名：它只决定这一帧有多清晰，不决定画面摆多大。
     *
     * [desktopWidth]/[desktopHeight] 是 ack 的**声明**：帧尺寸已知时它只当读数的对照
     * （见 [applySizeFacts]），帧尺寸未知时才临时充当形状。
     */
    fun offerFrame(rect: SourceRect, desktopWidth: Int?, desktopHeight: Int?) {
        // 与正在显示的那一帧逐字段相同：没有新几何，也就不需要等一帧（ack 的 Static 分支）。
        if (rect == source && desktopWidth == declaredWidth && desktopHeight == declaredHeight) {
            offeredFrame = null
            hasOfferedFrame = false
            return
        }
        offeredFrame = OfferedFrame(rect, desktopWidth, desktopHeight)
        hasOfferedFrame = true
    }

    /**
     * 把暂存的几何落地：**只在它对应的那一帧正要上屏时调用**。
     *
     * 返回 true 表示几何真的变了（调用方据此重排画面）。没有暂存时返回 false ——
     * 每帧都调一次是便宜的，调用方不必先问 [hasOfferedFrame]。
     */
    fun commitOfferedFrame(): Boolean {
        val next = offeredFrame ?: return false
        offeredFrame = null
        hasOfferedFrame = false
        source = next.source
        setRemoteSize(next.desktopWidth, next.desktopHeight)
        return true
    }

    /** 待落地的那一帧覆盖桌面的哪一块；没有暂存时就是当前显示的那一块。 */
    val pendingSource: SourceRect get() = offeredFrame?.source ?: source

    /**
     * 当前**可视区**在桌面上的归一矩形（上报给被控端算裁剪用）。
     *
     * 与 [fit] 的差别只有一条：不算橡皮筋位移。橡皮筋是"松手会弹回去"的一次性视觉反馈，
     * 把它算进上报值会让被控端按一个用户根本停不住的窗口去裁剪。
     */
    fun visibleRect(boxWidth: Double, boxHeight: Double): SourceRect {
        val content = contentLayout(boxWidth, boxHeight, withOverscroll = false)
        if (content.isEmpty) return source
        // 键盘弹出时可见区到键盘上沿为止，不是整个盒子。
        val visibleHeight = keyboard?.visibleHeight ?: boxHeight
        // 可视区在**桌面**上的比例区间：控件矩形投影到桌面矩形上，再夹进 0..1（黑边不计）。
        // 不从 [source] 里算：用户可能已经平移到当前帧之外那一块，上报的必须是「想看的」
        // 而不是「手里已有的」—— 否则被控端永远只会把已经发过的那一块再裁一次。
        val u0 = ((0.0 - content.offsetX) / content.contentWidth).coerceIn(0.0, 1.0)
        val u1 = ((boxWidth - content.offsetX) / content.contentWidth).coerceIn(0.0, 1.0)
        val v0 = ((0.0 - content.offsetY) / content.contentHeight).coerceIn(0.0, 1.0)
        val v1 = ((visibleHeight - content.offsetY) / content.contentHeight).coerceIn(0.0, 1.0)
        if (u1 <= u0 || v1 <= v0) return source
        return SourceRect(u0, v0, u1 - u0, v1 - v0)
    }

    /**
     * 可视区在本端设备上占多少像素（宽, 高）：上报 `device_px_*` 的唯一口径。
     *
     * 必须取「桌面矩形 ∩ 控件」而不是「比例 × 控件」：放大 2x 时可视区占桌面的一半，
     * 但它在屏幕上占的是**整个**控件宽 —— 按比例乘控件宽度会把 1:1 的目标报小一半，
     * 被控端照着少发一半像素，主控端再把它放大回去，文字糊成一片（而且 1:1 判定会
     * 把画面缩到 0.5x，这正是 2026-12-02 真机那条「放大后平移回缩」的另一半）。
     */
    fun visiblePixels(boxWidth: Double, boxHeight: Double): Pair<Double, Double> {
        val content = contentLayout(boxWidth, boxHeight, withOverscroll = false)
        if (content.isEmpty) return 0.0 to 0.0
        val visibleHeight = keyboard?.visibleHeight ?: boxHeight
        return minOf(content.contentWidth, boxWidth) to minOf(content.contentHeight, visibleHeight)
    }

    /**
     * **整块桌面**该按多少像素发（宽, 高）：整帧模式下的 `device_px_*` 口径。
     *
     * 算法就是"可视区像素 ÷ 可视区占桌面的比例"——用户看到的那一块有多少像素，整块桌面在
     * 同样的像素密度下就有多少。1x 适应窗口时可视区就是整块桌面，返回值与 [visiblePixels]
     * 逐值相同（升级不改变稳态）；放大 2x 时翻倍，整帧仍然按用户正在看的密度给。
     *
     * 上限是**桌面自己的像素**：桌面 1920 宽、屏幕只有 1216，再高的密度也换不来新像素，
     * 只是把同一个像素发两遍。桌面尺寸未知（首帧之前）时不设这个上限。
     */
    fun fullDevicePixels(boxWidth: Double, boxHeight: Double): Pair<Double, Double> {
        val (visibleWidth, visibleHeight) = visiblePixels(boxWidth, boxHeight)
        if (visibleWidth <= 0.0 || visibleHeight <= 0.0) return 0.0 to 0.0
        val rect = visibleRect(boxWidth, boxHeight)
        val width = if (rect.width > 0.0) visibleWidth / rect.width else visibleWidth
        val height = if (rect.height > 0.0) visibleHeight / rect.height else visibleHeight
        val desktopWidth = remoteWidth?.toDouble()?.takeIf { it > 0.0 }
        val cappedWidth = if (desktopWidth != null) minOf(width, desktopWidth) else width
        val desktopHeight = desktopWidth?.let { w ->
            if (aspectRatio > 0.0) w / aspectRatio else null
        }
        val cappedHeight = if (desktopHeight != null) minOf(height, desktopHeight) else height
        return cappedWidth to cappedHeight
    }

    /**
     * 更新远端**桌面**尺寸（像素）。
     *
     * 它是兜底口径：帧尺寸未知（首帧之前）时，只能拿被控端声明的这一对数当形状；
     * 帧尺寸一到，[setFrameSize] 的事实就盖过它（见 [applySizeFacts]）。
     *
     * 刻意**不**重置缩放：被控端换分辨率时用户的缩放意图依然有效，清掉会像画面自己跳了一下。
     * 锚点是归一化坐标，换分辨率后仍指向同一处内容。
     *
     * 调用方的判据只有一条：**这个数是不是整块桌面**。裁剪帧的尺寸只是桌面的一块，
     * 传进来会把画面按错的形状重摆一次 —— 那种情况应该喂 [setFrameSize]。
     */
    fun setRemoteSize(width: Int?, height: Int?) {
        declaredWidth = width
        declaredHeight = height
        applySizeFacts()
    }

    /**
     * 解码器报来一帧的**真实像素尺寸**：画面形状的唯一事实。
     *
     * 为什么必须与 [setRemoteSize] 分开：桌面尺寸可以是裁剪帧的反推值、也可以是被控端
     * 声明的值（两者都可能错），而「这一帧是 1216×738」是解码器从码流里解出来的，没有第二种
     * 说法。形状一旦以帧为准，任何一方说错桌面多大，最坏也只是画面位置偏一点，不会是变形
     * （2026-12-05 真机「1216×738 的桌面被拉成 908×932」，NYCD-149）。
     */
    fun setFrameSize(width: Int?, height: Int?) {
        frameWidth = width
        frameHeight = height
        applySizeFacts()
    }

    /**
     * 落定 [aspectRatio] 与 [remoteWidth]。
     *
     * 优先级：**ack 声明的桌面尺寸**（它是一条消息里的两个数、会话内恒定）> 帧像素 ÷ 当前
     * 裁剪窗口 > 16:9 兜底。反过来（帧优先）是 NYCD-149 的口径，被 2026-12-05 第三次现场
     * 推翻：帧与 ack 是两条消息，谁晚到都可能，把帧的测量误差按 1:1 带进桌面比例之后，
     * 裁剪槽位的形状跟着错（现场 1.56 而不是 1.78），画面被摆到视口外面去。
     * 两者不一致这件事由 [VideoGeometry.cropDrift] 记进日志，不改桌面形状。
     */
    private fun applySizeFacts() {
        val ackWidth = declaredWidth?.takeIf { it > 0 }
        val ackAspect = declaredAspect
        // 整帧语义下，**窄于声明桌面**的帧不许改写桌面（NYCD-312，2026-12-19）。
        // 被控端降档、上一档裁剪的残余帧都可能比桌面小；把它当成新桌面，桌面宽度就变成
        // 被控端上一次的输出宽度，而主控端又拿桌面宽度当 `device_px` 的上限报回去 ——
        // 被控端照它再压一次编码宽度，下一帧更小，画面一秒一跳（现场 16:02:23
        // `adaptive step=resolution 1920→1020→1920` 连跳三次）。
        // 判据刻意不对称：**宽于**声明的帧仍然说了算（NYCD-149 的 ack 把桌面报成
        // 主控端渲染区 908×932，1216×738 的帧才是真的），窄于声明的帧只能是编码产物。
        val narrowFrameContradictsAck = source.isFull &&
            VideoGeometry.isFrameSize(frameWidth, frameHeight) &&
            ackWidth != null && frameWidth!! < ackWidth &&
            ackAspect != null &&
            abs(VideoGeometry.frameAspect(frameWidth, frameHeight) / ackAspect - 1.0) >
            VideoGeometry.ASPECT_TOLERANCE
        aspectRatio = if (narrowFrameContradictsAck) {
            ackAspect!!
        } else {
            VideoGeometry.desktopAspectFor(
                declaredWidth, declaredHeight, frameWidth, frameHeight, source,
            )
        }
        remoteWidth = if (source.isFull && VideoGeometry.isFrameSize(frameWidth, frameHeight)) {
            // 取两者的**大**者：帧宽是桌面宽度的下限（NYCD-149 的实测帧），声明是桌面自己
            // 的宽度（降档后帧只有 1020，桌面仍是 1920）。任何一个都不许把另一个裁掉。
            maxOf(frameWidth!!, ackWidth ?: 0)
        } else {
            ackWidth ?: VideoGeometry.desktopWidth(frameWidth, source)
        }
        recomputeKeyboardLift()
    }


    /** ack 声明的桌面宽高比；没声明时 null。 */
    val declaredAspect: Double?
        get() = if (declaredWidth != null && declaredHeight != null &&
            declaredWidth!! > 0 && declaredHeight!! > 0
        ) {
            declaredWidth!!.toDouble() / declaredHeight!!
        } else {
            null
        }


    /**
     * 「100%」对应的缩放倍数：1 远端**桌面**像素对 1 设备像素。
     *
     * 为什么不能用 1.0x 代替：1.0x 是**适应屏幕**（contain）的比例，1920 宽的远端画面
     * 在 1080 宽的屏上只有 0.5625 的比例。用户点「100%」要看的是原始像素密度，
     * 那个倍数 = 桌面宽度 / 适应屏幕时内容的宽度。
     *
     * 宽度取自 [remoteWidth]（桌面），不是当前帧的宽度：裁剪帧的宽度只是桌面的一块，
     * 拿它算密度会把 100% 算成「这一小块铺满屏幕」，一按就把画面缩下去。
     *
     * 远端尺寸未知（还没收到第一帧）时返回 null：宁可让按钮这一下什么都不做，
     * 也不要按 16:9 兜底算出一个错的密度。
     */
    fun scaleForActualSize(boxWidth: Double, boxHeight: Double): Double? {
        val width = remoteWidth ?: return null
        if (width <= 0) return null
        val base = LetterboxFit.contain(boxWidth, effectiveBoxHeight(boxHeight), aspectRatio)
        if (base.isEmpty || base.contentWidth <= 0.0) return null
        return (width / base.contentWidth).coerceIn(minScale, maxScale)
    }

    /**
     * 当前这一帧画在控件里的矩形（含缩放、平移、橡皮筋）。
     *
     * 帧按 [source] 铺在**桌面矩形**对应的那一块上：整帧时与桌面矩形重合（与改之前逐位一致），
     * 裁剪时只占桌面矩形里属于自己的那一块 —— 帧的像素尺寸不参与任何几何计算，
     * 所以裁剪帧回来不会改变画面大小（见类注释）。
     *
     * 这也正是 [LetterboxFit.normalize] 要的形状：先落到帧内比例，再经 [source] 落到桌面。
     */
    fun fit(boxWidth: Double, boxHeight: Double): LetterboxFit {
        val content = contentLayout(boxWidth, boxHeight, withOverscroll = true)
        if (content.isEmpty) return content
        // 出口再核一次宽高比：稳态是恒等变换，凡是「桌面矩形 × source」与帧像素对不上
        // （ack 说错了形状，或者帧刚换、ack 还没到）都按帧重摆。宁可多一圈黑边，不许变形。
        return VideoGeometry.frameRect(content, source, frameWidth, frameHeight)
    }

    /**
     * 桌面在控件里的矩形（含缩放与平移）。[withOverscroll] 只影响显示：上报与落点都不吃橡皮筋。
     */
    private fun contentLayout(boxWidth: Double, boxHeight: Double, withOverscroll: Boolean): LetterboxFit {
        val boxH = effectiveBoxHeight(boxHeight)
        val base = LetterboxFit.contain(boxWidth, boxH, aspectRatio)
        if (base.isEmpty) return base
        val width = base.contentWidth * scale
        val height = base.contentHeight * scale
        if (width <= 0.0 || height <= 0.0) return LetterboxFit(0.0, 0.0, 0.0, 0.0)
        val offsetX = clampOffsetX(boxWidth, width, base, panX)
        val offsetY = clampOffsetY(boxH, height, base, panY)
        val kb = keyboard
        val lift = if (kb != null && !kb.fallback) kb.liftPx else 0.0
        return LetterboxFit(
            width,
            height,
            offsetX + if (withOverscroll) overscrollX else 0.0,
            offsetY - lift + if (withOverscroll) overscrollY else 0.0,
        )
    }

    /**
     * 锚点基准位（横向）：捏合落地时，内容左边缘应该落的位置。
     *
     * 锚点在这里只当「缩放中心」用，它按倍数线性插值：
     *   anchor = 0.5（居中）  → 基准 = (box - w) / 2   —— 与 contain 重合
     *   anchor = 0（贴左）     → 基准 = 0               —— 左侧顶满
     *   anchor = 1（贴右）     → 基准 = box - w         —— 右侧顶满
     * 这条线必须穿过「居中」，否则 scale = 1 时 offset ≠ contain 的 offset，
     * 三端一致性夹具（coordinate_cases.json，0 容差）立刻红。
     *
     * 它**只决定捏合的落点**：[clampOffsetX] 的可拖区间始终盖住整个内容，
     * 不再像旧实现那样按 `min(anchor, 1-anchor)` 收窄余量。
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
     * 横向可拖动余量：**只看溢出量**，与缩放锚点无关。
     *
     * 为什么必须和锚点解耦：双击放大的锚点就是点击位置，余量若按 `min(anchor, 1-anchor)`
     * 缩放，在屏幕边上双击放大就会把另一侧的桌面挤出可拖范围 —— 4x 横屏 anchorV≈0.926 时
     * 纵向只有 36% 的内容可达，用户的口径是「另一边永远够不到，必须重新缩放一次」。
     * 锚点仍然决定捏合时哪一点不动（见 [anchorBaseX]），但它不再限制能拖多远。
     */
    private fun horizontalSlack(boxWidth: Double, width: Double): Double = (width - boxWidth) / 2.0

    /** 纵向可拖动余量，与 [horizontalSlack] 同构。 */
    private fun verticalSlack(boxHeight: Double, height: Double): Double = (height - boxHeight) / 2.0

    /**
     * 横向偏移的钳制。
     *
     * 分两段，与 `coordinate_cases.json` 的 `spec.derive` 同口径：
     *
     * * 内容**不大于**视口（没得拖）：偏移只在「整幅都可见」的带子 `[0, 视口 - 内容]` 里，
     *   位置取**锚点基准位**（[anchorBaseX]）而不是居中位。为什么不能钉在居中位：钉住就等于
     *   这一轴不认缩放锚点 —— 竖屏看 16:9 桌面时纵向在 3.95x 之前永远走这一支，于是横向
     *   跟着手指、纵向从手指下面滑走（2026-12-04 真机「缩放不是同比例进行」）。
     *   `scale = 1` 时 `anchorBaseX` 恰好等于居中位，三端一致性夹具（1x、0 容差）逐位不变。
     *   拖动仍然推不动这一轴：偏移与 `pan` 无关，[applyPan] 消费到的是 0 增量。
     * * 内容**大于**视口（拖得动）：区间必须**盖住整个内容** —— `[居中 - slack, 居中 + slack]`
     *   正好把内容的两条边送到视口的两条边上，所以任何锚点放大后都能把任意一侧推到位。
     *   再把当前的锚点基准位并进区间：捏合刚落地时内容还停在锚点基准位上（例如在左侧
     *   黑边里捏合，锚点夹到内容左边缘），那一侧不该被夹回来让画面跳一下。锚点因此只影响
     *   捏合**落点**，不再限制拖动范围。
     */
    private fun clampOffsetX(boxWidth: Double, width: Double, base: LetterboxFit, pan: Double): Double {
        val centered = (boxWidth - width) / 2.0
        if (width <= boxWidth) return anchorBaseX(base, boxWidth).coerceIn(0.0, boxWidth - width)
        val slack = horizontalSlack(boxWidth, width)
        val anchor = anchorBaseX(base, boxWidth)
        val lo = minOf(anchor, centered - slack)
        val hi = maxOf(anchor, centered + slack)
        val wanted = if (pan.isFinite()) centered + pan else centered
        return wanted.coerceIn(lo, hi)
    }

    /** 纵向偏移的钳制，与 [clampOffsetX] 同构（含「放得下的一轴也认锚点」那一条）。 */
    private fun clampOffsetY(boxHeight: Double, height: Double, base: LetterboxFit, pan: Double): Double {
        val centered = (boxHeight - height) / 2.0
        if (height <= boxHeight) return anchorBaseY(base, boxHeight).coerceIn(0.0, boxHeight - height)
        val slack = verticalSlack(boxHeight, height)
        val anchor = anchorBaseY(base, boxHeight)
        val lo = minOf(anchor, centered - slack)
        val hi = maxOf(anchor, centered + slack)
        val wanted = if (pan.isFinite()) centered + pan else centered
        return wanted.coerceIn(lo, hi)
    }

    /**
     * 以可视区内的 [focusX]×[focusY] 为中心缩放 [factor] 倍。
     *
     * 返回 true 表示几何真的变了（调用方据此重排画面）。倍数被夹在 [minScale]×[maxScale]；
     * 夹住时锚点仍按**夹住后的实际倍数**重算，所以「捏到顶再往回捏」不会跳。
     *
     * 落点写进 pan：手指下那一点在缩放前后必须落在同一像素（缩放手感的生死线），
     * 而 pan 的基准是居中位，所以这里一次性把它换算过去。此后拖动只挪 pan。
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
        // 锚点必须在**桌面坐标**里取：它要与 anchorBaseX/Y 的基准同口径，而那个基准是桌面。
        // 用帧矩形取会在裁剪帧回来之后把锚点算成帧内比例 —— 捏合落点整体偏一段裁剪偏移。
        val before = contentLayout(boxWidth, boxHeight, withOverscroll = false)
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
        // 锚点那一点在缩放前后落在同一像素：它的位置就是 anchorBaseX/Y。pan 的基准是
        // 居中位，所以这里把落点换算成「相对居中」的偏移一次性写进 pan。
        // 这一步只搬一次：此后拖动只挪 pan，不会再去反解锚点。
        // 该轴没得拖（内容比视口小）时 pan 保持 0 —— 摆位仍由 [clampOffsetX]/[clampOffsetY]
        // 按锚点给出，否则这一轴就会钉在居中位、焦点在缩放前后从手指下面滑走。
        val boxH = effectiveBoxHeight(boxHeight)
        val base = LetterboxFit.contain(boxWidth, boxH, aspectRatio)
        val width = base.contentWidth * scale
        val height = base.contentHeight * scale
        panX = if (width <= boxWidth) {
            0.0
        } else {
            anchorBaseX(base, boxWidth) - centeredOffset(boxWidth, width)
        }
        panY = if (height <= boxH) {
            0.0
        } else {
            anchorBaseY(base, boxH) - centeredOffset(boxH, height)
        }
        return true
    }

    /**
     * 平移画面 [dxPx]×[dyPx]（控件像素，屏幕坐标系口径：正 = 手指往右/往下）。
     *
     * 返回 true 表示平移量真的变了（已夹到边界时连续拖动返回 false，调用方据此省掉重排）。
     *
     * 方向：**内容跟着手指走** —— 手指往右，画面往右；手指往下，画面往下。这正是用户对
     * 「拖一块图」的直觉，也与滚轮「正 delta = 内容下移」的跟手方向一致，两条输入不该有
     * 相反的方向。旧实现写的是 `pan - 位移`（当时按「拖动露出另一侧」的滚动条直觉推的），
     * 真机上表现就是「双指往右拖，画面往左跑」——用户 2026-11-28 报的「左右方向反了」。
     * 当时 `RemoteViewportTest` 里一条平移用例都没有，所以这个反向从改造那天起就没被任何
     * 断言盯住；现在由 `右拖画面往右走` / `下拖画面往下走` 钉死。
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
        val boxH = effectiveBoxHeight(boxHeight)
        val base = LetterboxFit.contain(boxWidth, boxH, aspectRatio)
        if (base.isEmpty) return false
        val width = base.contentWidth * scale
        val height = base.contentHeight * scale

        // 夹到合法区间，再换算回「相对居中位的偏移」。夹的是目标值而非增量，
        // 所以撞到边界后继续拖不会在状态里累计出一个假的偏移量。
        val targetX = clampOffsetX(boxWidth, width, base, panX + dxPx)
        val targetY = clampOffsetY(boxH, height, base, panY + dyPx)
        val nextX = targetX - clampOffsetX(boxWidth, width, base, 0.0)
        val nextY = targetY - clampOffsetY(boxH, height, base, 0.0)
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

    /** 复位到 1.0x（居中、无缩放、无平移）。画面仍是手里这一帧，所以 [source] 不动。 */
    fun reset() {
        overscrollX = 0.0
        overscrollY = 0.0
        scale = 1.0
        anchorU = 0.5
        anchorV = 0.5
        panX = 0.0
        panY = 0.0
        recomputeKeyboardLift()
    }

    /**
     * 会话结束时的复位：倍数、平移、**以及上一段会话的裁剪窗口与桌面尺寸**一起丢掉。
     *
     * 为什么不能只有 [reset]：`source` 与 `remoteWidth` 是**上一段会话**的事实。用户在 App
     * 里点「重连」（同一个进程，不重启）时留着它们，新会话会先按旧窗口换算落点 ——
     * 触摸被压进旧裁剪窗口那一块、并且被放大那么多倍，正好是「手指点在哪儿、远端光标不在
     * 哪儿」；更糟的是 [MainActivity.onRemoteVideoSize] 只在 `source.isFull` 时才采纳新桌面
     * 分辨率，于是连分辨率都停在上一段会话上，错位不会自愈。暂存的 ack 同样要丢：
     * 它描述的是上一段会话的那一帧，留下来会在新会话第一帧上屏时被 [commitOfferedFrame] 落地。
     *
     * 为什么不并进 [reset]：复位入口（双击缩回 / 缩放胶囊）用的也是 [reset]，那时手里还是
     * 裁剪帧，把 source 立刻改成「整块桌面」会让这一帧按整块桌面重摆一次 —— 画面会先跳一下
     * 再被下一帧纠正（2026-12-02 真机「放大后平移画面缩回」的同一类症状）。
     */
    fun resetForNewSession() {
        // 键盘避让是上一段会话的临时状态：会话结束一律清零（收起复位）。
        keyboard = null
        reset()
        source = SourceRect.FULL
        offeredFrame = null
        hasOfferedFrame = false
        // 帧尺寸也是上一段会话的事实（同一个进程里点「重连」不会重建解码器之外的任何东西，
        // 留着它新会话第一帧会先按旧分辨率摆一次）。
        frameWidth = null
        frameHeight = null
        setRemoteSize(null, null)
    }

    companion object {
        /** 下限 0.5x：再小就只是在放大黑边，看不清细节也点不准。 */
        const val MIN_SCALE: Double = 0.5

        /** 上限 4x：1080p 放大 4 倍后单像素已远大于屏幕像素，再放没有信息量。 */
        const val MAX_SCALE: Double = 4.0

        /** 浮点往返后 scale 很难恰好回到 1.0，判定「未缩放」留一点容差。 */
        const val SCALE_EPSILON: Double = 1e-6

        /** 双指平移的起效带宽：5% 以内视为「没放大」，applyPan 返回 false（双指拖动无效果）。 */
        const val PAN_SCALE_BAND: Double = 0.05

        /** 橡皮筋最大位移（dp）：超过 24dp 就像「画面被拽出来了」，不像弹性。 */
        const val MAX_OVERSCROLL_DP: Double = 24.0

        /** 回弹收尾阈值（控件像素）：小于半个像素就当已经回到原位。 */
        private const val SUBPIXEL: Double = 0.5

        /** 平移量小于该值视为 0（浮点残留）。 */
        const val PAN_EPSILON: Double = 1e-6
    }
}
