package com.nycdesk.app.input

/**
 * 被控端屏幕几何：归一坐标（0..1）↔ 当前显示像素。
 *
 * 为什么单独一层：`session.input.x_norm/y_norm`（0..10000）以**视频帧**为参照
 * （`docs/session-channels.md` §3.4），会话宿主 `HostInput` 已经把它除以 10000 变成 0..1，
 * 而 `dispatchGesture` 要的是**当前旋转下**的屏幕像素。手机一转屏宽高就互换：拿会话开始时
 * 缓存的尺寸去算，90° 时横坐标会落到屏幕外，180° 时两个轴都镜像 —— 而这两种错法都只会
 * 表现为「点偏了」，不会报任何错。这一层把「这次该用多大」收敛成一行纯函数，四个方向都能
 * 在 JVM 单测里钉住。
 *
 * 坐标系约定（与 `net/host/HostInput.kt` 的注释一致，不另造一套）：
 *   - 输入是**当前视频帧**的归一坐标（0..1）：0 = 最左/最上，1 = 最右/最下；
 *   - 视频帧的像素尺寸就是当前旋转下的显示尺寸（系统按当前方向出帧）；
 *   - 因此换算只需要「当前方向的宽高」，不再乘一个旋转矩阵 —— 旋转体现在宽高互换上。
 *     测试要覆盖的是「同一个归一坐标在四个方向下落到不同像素」，而不是矩阵乘法本身。
 *
 * 纯 Kotlin：零 `android.*`、零状态。屏幕参数由调用方（[AccessibilityInputSink]）每次注入时读活值。
 */
object ScreenGeometry {

    /** 归一坐标的合法区间（会话宿主传的是 0..1，不是 0..10000）。 */
    const val UNIT_MAX = 1f

    /** 显示像素尺寸。 */
    data class Bounds(val width: Int, val height: Int)

    /** 像素坐标（`dispatchGesture` 的入参单位）。 */
    data class PointPx(val x: Float, val y: Float)

    /**
     * 只认 0/90/180/270（`Display.getRotation()` 的全部取值）。
     *
     * 其它值按 0 处理而不是抛异常：注入是后台路径，抛出去只会变成一次没人看见的崩溃；
     * 按「不旋转」处理与 `Display` 的默认语义一致。
     */
    fun canonicalRotation(rotation: Int): Int = when (rotation) {
        0, 90, 180, 270 -> rotation
        else -> 0
    }

    /**
     * 自然方向（不旋转）的宽高 + 当前旋转 → 当前显示宽高。
     *
     * 90°/270° 互换宽高是唯一需要知道旋转的地方：`Display.getRealSize()` 给的是**当前方向**的
     * 尺寸，一旦把它当成自然方向缓存下来，下一次转屏就会算错。
     */
    fun orientedBounds(naturalWidth: Int, naturalHeight: Int, rotation: Int): Bounds {
        val width = naturalWidth.coerceAtLeast(0)
        val height = naturalHeight.coerceAtLeast(0)
        return when (canonicalRotation(rotation)) {
            90, 270 -> Bounds(height, width)
            else -> Bounds(width, height)
        }
    }

    /**
     * 归一坐标 → 当前方向显示像素，越界夹紧。
     *
     * 用 `width - 1` 而不是 `width`：归一坐标的 10000 表示「最右一列像素」，乘 `width` 会得到
     * 一个刚好在屏外的值（`GestureDescription` 会把它丢掉，表现为「点最右边没反应」）。
     */
    fun toPixels(xUnit: Float, yUnit: Float, width: Int, height: Int): PointPx {
        val w = width.coerceAtLeast(1)
        val h = height.coerceAtLeast(1)
        val u = clampUnit(xUnit)
        val v = clampUnit(yUnit)
        return PointPx(u * (w - 1), v * (h - 1))
    }

    private fun clampUnit(value: Float): Float =
        if (value.isNaN()) 0f else value.coerceIn(0f, UNIT_MAX)
}
