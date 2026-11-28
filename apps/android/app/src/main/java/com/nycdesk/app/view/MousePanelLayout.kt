package com.nycdesk.app.view

import com.nycdesk.app.input.TouchGestureTracker
import kotlin.math.PI
import kotlin.math.sqrt

/**
 * 浮动鼠标面板的**几何**：轮廓参数、控件矩形、面积、点是否落在轮廓里。纯 Kotlin，无 Android 依赖。
 *
 * 为什么不把这些数字直接写在 [MousePanelView] 里：用户要的是「看起来像鼠标 + 面积只剩一半」，
 * 而这两条在真机上只能靠肉眼看、靠截图数像素。放在这里之后，形状、面积、控件相对关系都成了
 * JVM 单测能钉住的事实（见 MousePanelLayoutTest），画与量读的是同一份常量。
 *
 * 坐标系是**面板内的 dp**（左上角原点），与绘制时的 px 只差一个 density。
 *
 * 形状的来由（照 ToDesk 那类浮动鼠标的物理直觉）：
 *   * 前缘两个大圆角 [FRONT_RADIUS_DP]：那是手指这一端，滚圆，也是左右键的起点；
 *   * 两侧从 [TAPER_START_DP] 开始各收进 [TAPER_DP]：上宽下窄，像握着的手掌端；
 *   * 后缘两个小圆角 [REAR_RADIUS_DP] 收尾；
 *   * 正中一条竖直的滚轮槽 [SLOT_WIDTH_DP] 宽，槽里自上而下是 ▲ / 中键 / ▼；
 *   * 槽下沿到后缘之间是一条竖直分隔线（左右两瓣的分界），也是「按空白处拖动」的那块。
 *
 * 面积为什么两个口径都给：改前那块是矩形（方形外框 = footprint）；改后是轮廓，外框四个角是空的。
 * 用户说「再小 50%」，按哪种量法都得成立，所以外框与轮廓分别有断言。
 */
object MousePanelLayout {

    // ---------------- 轮廓 ----------------

    const val WIDTH_DP = 112
    const val HEIGHT_DP = 136

    /** 前缘两角半径（手指这一端）。 */
    const val FRONT_RADIUS_DP = 39

    /** 后缘两角半径（手掌这一端）。 */
    const val REAR_RADIUS_DP = 26

    /** 每侧向后收窄多少 dp（上宽下窄的那点意思）。 */
    const val TAPER_DP = 10

    /** 从这一行开始收窄；再往下就是后缘圆角。 */
    const val TAPER_START_DP = 84

    // ---------------- 中缝 ----------------

    const val SLOT_WIDTH_DP = 44
    const val SLOT_TOP_DP = 2
    const val SLOT_BOTTOM_DP = 104

    /** 分隔线所在的那条竖线（面板中线）。 */
    const val SEAM_X_DP = WIDTH_DP / 2

    // ---------------- 控件 ----------------

    const val ARROW_WIDTH_DP = 36
    const val ARROW_HEIGHT_DP = 26

    const val UP_TOP_DP = 6
    const val MIDDLE_DP = 38

    /// 中键与箭头之间留出的间隔（[MousePanelPalette.ICON_GAP_DP]）：贴在一起就成了一根长条，
    /// 「点哪里是中键、点哪里是滚轮」分不出来。三段间隔由同一份常量推出来，不会各写一个数。
    const val ICON_GAP_DP = MousePanelPalette.ICON_GAP_DP

    const val MIDDLE_TOP_DP = UP_TOP_DP + ARROW_HEIGHT_DP + ICON_GAP_DP
    const val DOWN_TOP_DP = MIDDLE_TOP_DP + MIDDLE_DP + ICON_GAP_DP

    /** 左右两瓣（按键条）的上下沿：下面留出 [HEIGHT_DP] − [HALF_BOTTOM_DP] 的手掌区。 */
    const val HALF_TOP_DP = 8
    const val HALF_BOTTOM_DP = 108

    const val RELEASE_DP = 22
    const val RELEASE_LEFT_DP = 84
    const val RELEASE_TOP_DP = 24

    /** 面板上的三颗锁存键：顺序就是摆放顺序（左 → 中 → 右）。 */
    val BUTTONS: List<String> = listOf(
        TouchGestureTracker.BUTTON_LEFT,
        TouchGestureTracker.BUTTON_MIDDLE,
        TouchGestureTracker.BUTTON_RIGHT,
    )

    /** 面板内的一个矩形（dp）。坐标右/下开区间，与 `android.graphics.Rect` 同一口径。 */
    data class Box(val leftDp: Float, val topDp: Float, val rightDp: Float, val bottomDp: Float) {
        val widthDp: Float get() = rightDp - leftDp
        val heightDp: Float get() = bottomDp - topDp
        val centerXDp: Float get() = (leftDp + rightDp) / 2f
        val centerYDp: Float get() = (topDp + bottomDp) / 2f

        fun overlaps(other: Box): Boolean =
            leftDp < other.rightDp && other.leftDp < rightDp && topDp < other.bottomDp && other.topDp < bottomDp

        fun contains(other: Box): Boolean =
            other.leftDp >= leftDp && other.rightDp <= rightDp && other.topDp >= topDp && other.bottomDp <= bottomDp

        fun contains(xDp: Float, yDp: Float): Boolean =
            xDp >= leftDp && xDp < rightDp && yDp >= topDp && yDp < bottomDp
    }

    fun slot(): Box = Box((WIDTH_DP - SLOT_WIDTH_DP) / 2f, SLOT_TOP_DP.toFloat(),
        (WIDTH_DP + SLOT_WIDTH_DP) / 2f, SLOT_BOTTOM_DP.toFloat())

    fun leftHalf(): Box = Box(0f, HALF_TOP_DP.toFloat(), slot().leftDp, HALF_BOTTOM_DP.toFloat())

    fun rightHalf(): Box = Box(slot().rightDp, HALF_TOP_DP.toFloat(), WIDTH_DP.toFloat(), HALF_BOTTOM_DP.toFloat())

    fun upArrow(): Box = Box(SEAM_X_DP - ARROW_WIDTH_DP / 2f, UP_TOP_DP.toFloat(),
        SEAM_X_DP + ARROW_WIDTH_DP / 2f, (UP_TOP_DP + ARROW_HEIGHT_DP).toFloat())

    fun middleButton(): Box = Box(SEAM_X_DP - MIDDLE_DP / 2f, MIDDLE_TOP_DP.toFloat(),
        SEAM_X_DP + MIDDLE_DP / 2f, (MIDDLE_TOP_DP + MIDDLE_DP).toFloat())

    fun downArrow(): Box = Box(SEAM_X_DP - ARROW_WIDTH_DP / 2f, DOWN_TOP_DP.toFloat(),
        SEAM_X_DP + ARROW_WIDTH_DP / 2f, (DOWN_TOP_DP + ARROW_HEIGHT_DP).toFloat())

    fun releaseDot(): Box = Box(RELEASE_LEFT_DP.toFloat(), RELEASE_TOP_DP.toFloat(),
        (RELEASE_LEFT_DP + RELEASE_DP).toFloat(), (RELEASE_TOP_DP + RELEASE_DP).toFloat())

    /** 全部控件矩形（不含槽与分隔线，它们只是装饰）。单测按这张表逐颗检查。 */
    fun controls(): List<Pair<String, Box>> = listOf(
        "左半" to leftHalf(),
        "右半" to rightHalf(),
        "▲" to upArrow(),
        "中键" to middleButton(),
        "▼" to downArrow(),
        "全部释放" to releaseDot(),
    )

    // ---------------- 形状：边缘、命中、面积 ----------------

    /**
     * 第 [yDp] 行（0 = 前缘）上轮廓的左右边界。
     *
     * 四段拼起来，与 [MousePanelView] 画路径时用的圆弧/直线一一段段对应：
     * 前缘圆角带、直边带、收窄带、后缘圆角带。返回 null 表示这一行整行都在轮廓外。
     */
    fun edgesAt(yDp: Float): Pair<Float, Float>? {
        if (yDp < 0f || yDp >= HEIGHT_DP) return null
        val front = FRONT_RADIUS_DP.toFloat()
        val rear = REAR_RADIUS_DP.toFloat()
        val width = WIDTH_DP.toFloat()
        val taper = TAPER_DP.toFloat()
        if (yDp < front) {
            // 前缘圆角：圆心 (front, front)，半径 front。y=0 时只剩上沿的中点。
            val dy = front - yDp
            val half = sqrt((front * front - dy * dy).coerceAtLeast(0f))
            return (front - half) to (width - front + half)
        }
        if (yDp < TAPER_START_DP) return 0f to width
        val rearStart = (HEIGHT_DP - REAR_RADIUS_DP).toFloat()
        if (yDp < rearStart) {
            val t = (yDp - TAPER_START_DP) / (rearStart - TAPER_START_DP)
            val inset = taper * t
            return inset to (width - inset)
        }
        // 后缘圆角：圆心 (taper + rear, rearStart) 与镜像。
        val dy = yDp - rearStart
        val inner = sqrt((rear * rear - dy * dy).coerceAtLeast(0f))
        return (taper + rear - inner) to (width - taper - rear + inner)
    }

    /** 某一行上轮廓的可见宽度（给「上宽下窄」的断言用）。 */
    fun widthAt(yDp: Float): Float {
        val edges = edgesAt(yDp) ?: return 0f
        return edges.second - edges.first
    }

    /** 点是否落在鼠标轮廓内。面板的点击区域以它为准（外框的四个空角不归面板）。 */
    fun contains(xDp: Float, yDp: Float): Boolean {
        val edges = edgesAt(yDp) ?: return false
        return xDp >= edges.first && xDp < edges.second
    }

    /** 外框面积：面板占用的矩形（改前那块就是纯矩形，所以这个数与改前同口径）。 */
    fun boundingBoxAreaDp2(): Float = WIDTH_DP.toFloat() * HEIGHT_DP.toFloat()

    /**
     * 轮廓面积（解析解）：前缘圆角带 + 直边带 + 收窄带 + 后缘圆角带。
     *
     * 一个圆角带里被切掉的总面积是 2×(r² − πr²/4)：圆角外侧那块空白的面积。
     */
    fun silhouetteAreaDp2(): Float {
        val front = FRONT_RADIUS_DP.toFloat()
        val rear = REAR_RADIUS_DP.toFloat()
        val width = WIDTH_DP.toFloat()
        val taper = TAPER_DP.toFloat()
        val cornerCut = { r: Float -> r * r * (1f - PI.toFloat() / 4f) }
        val frontBand = width * front - 2f * cornerCut(front)
        val straightBand = width * (TAPER_START_DP - front)
        val taperBand = (width - taper) * (HEIGHT_DP - rear - TAPER_START_DP)
        val rearBand = (width - 2f * taper) * rear - 2f * cornerCut(rear)
        return frontBand + straightBand + taperBand + rearBand
    }

    /**
     * 改前的面板尺寸：真机 logcat 实测 `panel_rect=569x411`（stage 2400x1080，density 2.75）。
     * 记在这里是为了让「面积只剩一半」这条验收有个可比的基准，而不是每处各写一个约数。
     */
    const val OLD_WIDTH_DP = 569f / 2.75f
    const val OLD_HEIGHT_DP = 411f / 2.75f
    const val OLD_AREA_DP2 = OLD_WIDTH_DP * OLD_HEIGHT_DP
}
