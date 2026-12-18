package com.nycdesk.app.input

import kotlin.math.abs

/**
 * 「同位快速二连按」判定（DESK-05）：一次点击的第二下要不要省掉定位帧。
 *
 * 为什么需要：Windows 的双击判定认的是**两次 down 的落点与间隔**。第二次 down 的定位帧
 * 只要带着手抖后的新坐标（哪怕只差几像素），两次 down 就落不进双击矩形，Windows 判成
 * 两次独立单击 —— 用户看到的是「双击打不开文件」。修法是第二次 down 不发定位帧，让宿主
 * 在第一下的确切位置上看到连续的 down…down；三连按自然延伸成三击（选中段落）。
 *
 * 两条触发路（满足其一）：
 *  1. [onDown] 带 [fromDoubleTap] —— 手势层已判定这是双击的第二下（阈值是本端 tapSlop，
 *     折算到协议坐标比这里的宽容差更大），直接信任；
 *  2. 同一按键两次按下、间隔 ≤ [windowMs]（Windows 默认 `GetDoubleClickTime`）、落点差
 *     ≤ [tolerance]（0..10000 口径）—— 覆盖鼠标面板/锁存等不走手势层的点击路径。
 *
 * 纯状态 + 纯判定，零 android 依赖，JVM 单测可逐帧驱动。
 */
class DoubleTapFramer(
    private val windowMs: Long = DEFAULT_WINDOW_MS,
    private val tolerance: Int = DEFAULT_TOLERANCE,
) {
    private var lastDownButton: String? = null
    private var lastDownX = 0
    private var lastDownY = 0
    private var lastDownAtMs = -1L

    /**
     * 记录一次按下（每次 down 都要过这里，判定与记录用同一次调用），并返回它是否是
     * 「双击的第二下」。[nowMs] 用单调时钟（调用方传 `SystemClock.elapsedRealtime()`）。
     */
    fun onDown(button: String, point: NormalizedPoint, nowMs: Long, fromDoubleTap: Boolean): Boolean {
        val quickRepeat = button == lastDownButton &&
            nowMs - lastDownAtMs in 0..windowMs &&
            (fromDoubleTap || (abs(point.x - lastDownX) <= tolerance && abs(point.y - lastDownY) <= tolerance))
        lastDownButton = button
        lastDownX = point.x
        lastDownY = point.y
        lastDownAtMs = nowMs
        return quickRepeat
    }

    companion object {
        /** Windows 默认 `GetDoubleClickTime`。 */
        const val DEFAULT_WINDOW_MS: Long = 500L

        /**
         * 「同一位置」的宽容差（0..10000 口径）：1920 宽下 ≈29px、1080 高下 ≈16px。
         * 覆盖同一图标两次轻点的手抖；相邻两个桌面图标（≥40px）不会被并成一次双击。
         */
        const val DEFAULT_TOLERANCE: Int = 150
    }
}
