package com.nycdesk.app.view

import kotlin.math.hypot
import kotlin.math.roundToInt

/**
 * 键盘面板的位置：归一化锚点 + 夹取 + 拖动判定。纯 Kotlin，零 `android.*` 依赖。
 *
 * 不复用 `FloatingToolbar.place`：那条永远「整块落在可视区内」，而输入法把 stage 压得比
 * 面板还矮时无解，只能退到「至少露出 [MIN_VISIBLE_DP]」。夹取因此有两档 —— 放得下就整块
 * 在内（拖出屏幕会被拉回），放不下就只保证露出的那段。
 *
 * 两档都是一个可逆的一维映射（[axisPosition] / [axisFraction]）：归一化再反解必须落回原位，
 * 否则每次松手面板都会跳一小段。
 */
object KeyboardShelf {

    /** 面板至少露出的部分（dp）：48 与触摸下限同值 —— 露得出 48dp 才抓得住它拖回来。 */
    const val MIN_VISIBLE_DP = 48

    /** 默认落在底部居中：拇指够得到，也不挡画面中间。 */
    val DEFAULT = ToolbarAnchor(xFraction = 0.5, yFraction = 1.0)

    /** 面板尺寸（像素）。 */
    data class Box(val width: Int, val height: Int)

    /** 摆面板的那块可视区（像素）+ 两条约束：最少露出多少、底部要给底栏让出多少。 */
    data class Area(val width: Int, val height: Int, val minVisiblePx: Int, val bottomInsetPx: Int)

    /** 某个轴上允许的左上角范围（闭区间）。 */
    data class Range(val low: Int, val high: Int) {
        val span: Int get() = (high - low).coerceAtLeast(0)
    }

    /** 面板左上角像素位置。 */
    data class Position(val left: Int, val top: Int)

    /** 默认位置躲开底栏：底栏厚 [UiPalette.DOCK_DP] 加一道缝，否则面板底边正好压住退出入口。 */
    fun bottomInsetPx(density: Float): Int =
        UiPalette.px(UiPalette.DOCK_DP + UiPalette.SHEET_GAP_DP, density)

    /**
     * 底部让位：底栏占位与系统输入法浮层取大者。
     *
     * 沉浸式 `setDecorFitsSystemWindows(false)` 下 adjustResize 不压矮 stage，IME 直接盖在
     * stage 底部；只让底栏会让面板/直连键条整块藏进系统键盘后面（NYCD-513）。
     */
    fun bottomInsetPx(dockInsetPx: Int, imeOverlapPx: Int): Int = maxOf(dockInsetPx, imeOverlapPx)

    /** 键盘上方的可见区高度（stage 高度扣掉被 IME 浮层盖住的那段）。 */
    fun visibleHeightPx(stageHeightPx: Int, imeOverlapPx: Int): Int {
        val stage = stageHeightPx.coerceAtLeast(0)
        return (stage - imeOverlapPx.coerceIn(0, stage)).coerceAtLeast(0)
    }

    /** 水平方向的合法范围。 */
    fun horizontalRange(box: Box, area: Area): Range =
        axisRange(box.width, area.width, area.minVisiblePx)

    /** 垂直方向的合法范围（底部躲开 [bottomInsetPx]）。 */
    fun verticalRange(box: Box, area: Area): Range =
        axisRange(box.height, area.height - area.bottomInsetPx.coerceAtLeast(0), area.minVisiblePx)

    /** 归一化位置 → 该轴左上角像素（落在 [range] 里）。 */
    fun axisPosition(fraction: Double, range: Range): Int {
        if (range.span <= 0) return range.low
        val f = if (fraction.isFinite()) fraction.coerceIn(0.0, 1.0) else 1.0
        return (range.low + f * range.span).roundToInt().coerceIn(range.low, range.high)
    }

    /** 该轴左上角像素 → 归一化位置（[axisPosition] 的逆）。 */
    fun axisFraction(position: Int, range: Range): Double {
        if (range.span <= 0) return 0.5
        return ((position - range.low).toDouble() / range.span).coerceIn(0.0, 1.0)
    }

    /** 面板左上角像素位置。 */
    fun place(anchor: ToolbarAnchor, box: Box, area: Area): Position = Position(
        left = axisPosition(anchor.xFraction, horizontalRange(box, area)),
        top = axisPosition(anchor.yFraction, verticalRange(box, area)),
    )

    /** 松手处 → 锚点。与 [place] 严格互逆，否则松手时面板会跳一下。 */
    fun normalize(
        left: Int,
        top: Int,
        box: Box,
        area: Area,
        previous: ToolbarAnchor = DEFAULT,
    ): ToolbarAnchor = ToolbarAnchor(
        xFraction = axisFraction(left, horizontalRange(box, area)),
        yFraction = axisFraction(top, verticalRange(box, area)),
        collapsed = previous.collapsed,
    )

    /**
     * 解析落盘的位置：坏值一律回到本面板的 [DEFAULT]。
     *
     * 不用 [ToolbarAnchor.decode] 的回落值 —— 那是「贴右下」（工具条的默认），会把键盘面板
     * 甩到角落里去。
     */
    fun decode(raw: String?): ToolbarAnchor {
        if (raw.isNullOrBlank()) return DEFAULT
        val parts = raw.split(',')
        // 收起位不解析：键盘面板没有收起态，读了它只会让「坏值回落」落到一个不是默认的值上。
        return ToolbarAnchor(
            parseFraction(parts, 0, DEFAULT.xFraction),
            parseFraction(parts, 1, DEFAULT.yFraction),
            DEFAULT.collapsed,
        )
    }
}

/** 单轴合法范围：放得下就整块在内，放不下就只保「露出 [minVisible]」。 */
private fun axisRange(size: Int, area: Int, minVisible: Int): KeyboardShelf.Range {
    if (size <= 0 || area <= 0) return KeyboardShelf.Range(0, 0)
    val visible = minVisible.coerceIn(0, minOf(size, area))
    return if (size <= area) {
        KeyboardShelf.Range(0, area - size)
    } else {
        KeyboardShelf.Range(visible - size, area - visible)
    }
}

/**
 * 拖动判定：越过阈值才算拖，阈值以内原样交给底下的按键。
 *
 * 位移一律按**屏幕坐标**（rawX/rawY）：拖动中面板自己在动，用它自己的坐标系算会让
 * 「手指不动、面板自己滑走」（与 `installAnchoredDrag` 同因）。
 */
class KeyboardDrag(private val slopPx: Float) {

    private var downX = 0f
    private var downY = 0f
    private var startLeft = 0
    private var startTop = 0

    /** 这次手势是否已经越过阈值（越过之后就一直算拖）。 */
    var dragging: Boolean = false
        private set

    private var armed = false

    /** 按下时的屏幕坐标与面板左上角。 */
    fun down(rawX: Float, rawY: Float, left: Int, top: Int) {
        downX = rawX
        downY = rawY
        startLeft = left
        startTop = top
        dragging = false
        armed = true
    }

    /** 是否刚越过阈值：第一次越过返回 true（调用方此时接管手势），之后恒 false。 */
    fun justExceeded(rawX: Float, rawY: Float): Boolean {
        if (!armed || dragging) return false
        if (hypot(rawX - downX, rawY - downY) <= slopPx) return false
        dragging = true
        return true
    }

    /** 拖动中的期望左上角（未夹取；夹取由 [KeyboardShelf] 负责）。 */
    fun position(rawX: Float, rawY: Float): Pair<Int, Int> =
        (startLeft + (rawX - downX)).roundToInt() to (startTop + (rawY - downY)).roundToInt()

    /** 松手：返回这次手势是否拖动过（true 表示不该再当成一次点击）。 */
    fun up(): Boolean {
        val moved = dragging
        dragging = false
        armed = false
        return moved
    }

    /** 手势被系统收走（CANCEL）：与松手同样回到静止，但不触发点击。 */
    fun cancel() {
        dragging = false
        armed = false
    }
}
