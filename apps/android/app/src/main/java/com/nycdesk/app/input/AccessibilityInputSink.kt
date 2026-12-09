package com.nycdesk.app.input

import android.accessibilityservice.AccessibilityService
import android.accessibilityservice.GestureDescription
import android.content.Context
import android.hardware.display.DisplayManager
import android.graphics.Path
import android.os.Bundle
import android.view.Display
import android.view.accessibility.AccessibilityNodeInfo

/**
 * 被控端的注入实现：`InputSink`（thread 191 定义于 `net/host/InputSink.kt`）。
 *
 * 191 落地接口文件后，把类头改成 `class AccessibilityInputSink(...) : InputSink` 即可，
 * 方法签名与规格逐字一致，**不需要改实现**。接口没落地之前按规格原样提供同名方法。
 *
 * 分工：
 *   - 决策与合并（按帧、清场、按键翻译）在 [InjectionEngine]，JVM 可测；
 *   - 本类只做 Android 侧的翻译：`dispatchGesture`、`ACTION_SET_TEXT`、`performGlobalAction`。
 *
 * 坐标口径（见 [ScreenGeometry] 与 `net/host/HostInput.kt` 的注释）：`x`/`y` 是归一坐标
 * **0..1**（`HostInput` 已把协议里的 `x_norm/y_norm` 除以 10000），不是像素。屏幕尺寸与旋转
 * 每帧都可能变，只有注入这一刻的活值才算得对 —— 所以这里**不要**缓存宽高。
 *
 * 能力边界（如实报，不假装）：
 *   - 点击/滑动/长按：可（`dispatchGesture`）；
 *   - 文字：可（`ACTION_SET_TEXT`，需要焦点输入框）；
 *   - Back/Enter/Delete/Tab：可；方向键、功能键、按住不放的组合键：**不可**（无障碍没有按键通道）；
 *   - 滚轮：用一次短滑动近似；
 *   - 拖动只在抬手时落到设备上（`dispatchGesture` 没有增量路径，见 [InjectionEngine] 注释）。
 */
class AccessibilityInputSink(
    private val service: () -> NycdeskAccessibilityService? = { NycdeskAccessibilityService.connected },
    private val display: (AccessibilityService) -> ScreenGeometry.Bounds = { AndroidDisplay.currentBounds(it) },
    output: InjectionEngine.Output? = null,
) {

    private val output: InjectionEngine.Output = output ?: AndroidOutput(service)
    private val engine = InjectionEngine(
        ready = { service() != null },
        bounds = {
            val current = service()
            if (current == null) ScreenGeometry.Bounds(0, 0) else display(current)
        },
        output = this.output,
    )

    /** 无障碍服务是否连着（`dispatchGesture` 只有在这个前提下才可能成功）。 */
    fun isReady(): Boolean = engine.isReady()

    /** 不可用原因；可用时为 null。文案可直接显示给用户。 */
    fun notReadyReason(): String? = engine.notReadyReason()

    /**
     * `deltaX`/`deltaY` 是协议 `dx`/`dy`（相对位移）。触屏注入只认绝对坐标，所以这里刻意不用它们：
     * 用相对位移去挪一个不存在的光标，只会让点击落在上一次的位置。滚轮另有 [onWheel]。
     */
    @Suppress("UNUSED_PARAMETER")
    fun onPointer(action: Int, x: Float, y: Float, button: Int, deltaX: Float, deltaY: Float) {
        engine.onPointer(action, x, y, button)
    }

    fun onKey(action: Int, keysym: Int, text: String?) {
        engine.onKey(action, keysym, text)
    }

    fun onWheel(deltaX: Int, deltaY: Int) {
        engine.onWheel(deltaX, deltaY)
    }

    /** 断开被控时必须调用；见 [InjectionEngine.releaseAll]。 */
    fun releaseAll() {
        engine.releaseAll()
    }

    /** 测试用：内部状态（按住的键、正在攒的手势点数）。 */
    internal fun engineState(): Pair<Set<Int>, Int> = engine.held to engine.pendingPoints

    /** 平台层的出口：把 [InjectionEngine.Output] 翻成 Android API。 */
    private class AndroidOutput(
        private val service: () -> AccessibilityService?,
    ) : InjectionEngine.Output {

        override fun stroke(points: List<ScreenGeometry.PointPx>, durationMs: Long): Boolean {
            val target = service() ?: return false
            if (points.isEmpty()) return false
            val path = Path()
            path.moveTo(points[0].x, points[0].y)
            for (index in 1 until points.size) path.lineTo(points[index].x, points[index].y)
            val duration = durationMs.coerceIn(1L, InjectionEngine.MAX_GESTURE_MS)
            val gesture = GestureDescription.Builder()
                .addStroke(GestureDescription.StrokeDescription(path, 0L, duration))
                .build()
            return target.dispatchGesture(gesture, null, null)
        }

        override fun appendText(text: String): Boolean {
            val node = focusedEditable() ?: return false
            val current = node.text?.toString().orEmpty()
            return setText(node, current + text)
        }

        override fun deleteBackward(): Boolean {
            val node = focusedEditable() ?: return false
            val current = node.text?.toString().orEmpty()
            if (current.isEmpty()) return false
            val cut = current.offsetByCodePoints(current.length, -1)
            return setText(node, current.substring(0, cut))
        }

        override fun globalAction(action: Int): Boolean = service()?.performGlobalAction(action) == true

        override fun release() {
            // dispatchGesture 没有撤销入口；DOWN..UP 之间的路径还没有派发过（见 InjectionEngine），
            // 所以这里没有留在设备上的触摸。清掉节点引用即可。
        }

        private fun focusedEditable(): AccessibilityNodeInfo? {
            val target = service() ?: return null
            val root = target.rootInActiveWindow ?: return null
            val focused = root.findFocus(AccessibilityNodeInfo.FOCUS_INPUT) ?: return null
            return if (focused.isEditable) focused else null
        }

        /**
         * 用 `ACTION_SET_TEXT` 整段替换（API 21+ 的基础能力）。
         *
         * 为什么不逐字符发按键：无障碍没有按键注入通道，而 `ACTION_SET_TEXT` 是唯一能把
         * 中文等非键盘字符落到输入框里的方式。替换后把光标放到末尾，否则下一次追加会插到开头。
         */
        private fun setText(node: AccessibilityNodeInfo, text: String): Boolean {
            val args = Bundle().apply {
                putCharSequence(AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE, text)
            }
            var ok = node.performAction(AccessibilityNodeInfo.ACTION_SET_TEXT, args)
            if (!ok) {
                node.refresh()
                ok = node.performAction(AccessibilityNodeInfo.ACTION_SET_TEXT, args)
            }
            if (ok) {
                val selection = Bundle().apply {
                    putInt(AccessibilityNodeInfo.ACTION_ARGUMENT_SELECTION_START_INT, text.length)
                    putInt(AccessibilityNodeInfo.ACTION_ARGUMENT_SELECTION_END_INT, text.length)
                }
                runCatching { node.performAction(AccessibilityNodeInfo.ACTION_SET_SELECTION, selection) }
            }
            return ok
        }
    }

    /** 当前显示几何的唯一读数点：自然尺寸 + 旋转 → 当前方向像素。 */
    internal object AndroidDisplay {

        fun currentBounds(service: AccessibilityService): ScreenGeometry.Bounds {
            val natural = naturalOf(service) ?: return ScreenGeometry.Bounds(0, 0)
            return ScreenGeometry.orientedBounds(natural.width, natural.height, natural.rotation)
        }

        /**
         * `Display.getRealSize()` 给的是**当前方向**的尺寸（转屏后宽高已互换），
         * 所以要先把自然尺寸还原出来，再交给 [ScreenGeometry.orientedBounds] ——
         * 两份换算必须来自同一个旋转值，否则 90°/270° 会互相抵消成没转。
         */
        fun naturalOf(service: AccessibilityService): NaturalDisplay? {
            val manager = service.getSystemService(Context.DISPLAY_SERVICE) as? DisplayManager ?: return null
            val display = manager.getDisplay(Display.DEFAULT_DISPLAY) ?: return null
            val point = android.graphics.Point()
            @Suppress("DEPRECATION")
            display.getRealSize(point)
            val rotation = rotationOf(display)
            val swapped = rotation == 90 || rotation == 270
            return NaturalDisplay(
                width = if (swapped) point.y else point.x,
                height = if (swapped) point.x else point.y,
                rotation = rotation,
            )
        }

        private fun rotationOf(display: Display): Int = try {
            when (display.rotation) {
                android.view.Surface.ROTATION_90 -> 90
                android.view.Surface.ROTATION_180 -> 180
                android.view.Surface.ROTATION_270 -> 270
                else -> 0
            }
        } catch (_: Exception) {
            0
        }
    }

    /** 自然方向尺寸 + 当前旋转（`0/90/180/270`）。 */
    internal data class NaturalDisplay(val width: Int, val height: Int, val rotation: Int)
}
