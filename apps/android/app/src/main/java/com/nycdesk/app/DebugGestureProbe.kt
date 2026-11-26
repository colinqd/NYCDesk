package com.nycdesk.app

import android.app.Activity
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.ApplicationInfo
import android.os.SystemClock
import android.view.InputDevice
import android.view.MotionEvent
import android.view.View
import android.widget.EditText
import com.nycdesk.app.view.InputPadView

/**
 * 调试变体专用的手势注入通道（**只在可调试构建里注册**）。
 *
 * 为什么需要它：双指手势（滚轮、捏合缩放）无法从 adb 表达——`adb shell input` 只发单指，
 * 本机没有 root，`sendevent` 写 /dev/input 被 SELinux 拒绝，instrumentation 在这台机器上
 * 起不来。要自动化验收「双指滑动 → 远端滚轮」，只能在进程内把**真实的 MotionEvent**
 * 序列喂给 [InputPadView]。
 *
 * 边界（刻意收窄）：
 *   * 只在 `android:debuggable=true` 的构建里注册；release 构建里这个类不会被注册，
 *     也不接受任何广播（`attach` 一进来就返回），从部署形态上就不存在这条路径。
 *   * 只做「产生触摸事件」，不碰协议、不发包、不做坐标换算——事件进入 View 之后
 *     走的手势判定、归一化、发送路径与真人手指完全同一条。
 *   * 用法：`adb shell am broadcast -a com.nycdesk.app.DEBUG_GESTURE --es gesture scroll --ei dy 400`
 */
object DebugGestureProbe {
    const val ACTION = "com.nycdesk.app.DEBUG_GESTURE"

    fun attach(
        activity: Activity,
        padProvider: () -> InputPadView?,
        fieldProvider: () -> EditText? = { null },
    ) {
        if (!isDebuggable(activity)) return
        val receiver = object : BroadcastReceiver() {
            override fun onReceive(context: Context, intent: Intent) {
                when (intent.getStringExtra("gesture")) {
                    "scroll" -> padProvider()?.let { injectTwoFingerVertical(it, intent.getIntExtra("dy", 300)) }
                    "clear" -> fieldProvider()?.let { field ->
                        activity.runOnUiThread { field.setText("") }
                    }
                    // 只把**字符**塞进软键盘输入框：TextWatcher → SoftKeyboardBridge →
                    // TextDiffPlanner → 网络，这一整条产品链路是真的。被替换的只有
                    // 「用户的手指 / 系统输入法」这一段——MIUI + 搜狗把整串字母留在组合态，
                    // `adb shell input text` 又在这个 ROM 上随机丢字符，用它们测等于在测输入法。
                    "type" -> fieldProvider()?.let { field ->
                        val text = intent.getStringExtra("text") ?: return
                        activity.runOnUiThread {
                            field.requestFocus()
                            field.append(text)
                        }
                    }
                }
            }
        }
        @Suppress("UnspecifiedRegisterReceiverFlag")
        activity.registerReceiver(receiver, IntentFilter(ACTION))
    }

    private fun isDebuggable(context: Context): Boolean =
        (context.applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE) != 0

    /**
     * 双指竖向滑动：两指同时向下移动 dy 像素，中点位移超过拖动阈值后由手势层按
     * 「双指滚动」定性，累积换算成滚轮 notch（阈值见 TouchGestureTracker 的常量）。
     */
    private fun injectTwoFingerVertical(pad: InputPadView, dy: Int) {
        val width = pad.width
        val height = pad.height

        if (width <= 0 || height <= 0) return
        val centerX = width / 2f
        val centerY = height / 2f
        val halfSpan = height / 4f
        val step = 8f
        val total = dy.toFloat()
        val steps = (kotlin.math.abs(total) / step).toInt().coerceAtLeast(1)
        val delta = total / steps

        var clock = SystemClock.uptimeMillis()
        val downTime = clock
        // 名字不能叫 y：在 PointerCoords 的 apply 块里，裸写 y 会解析成
        // PointerCoords.y（接收者成员优先于外层局部变量），于是 x 对、y 恒为 0，
        // 手势永远没有位移 —— 滚轮一个 notch 都发不出来（踩过一次）。
        var pathY = centerY

        fun send(action: Int, pointerCount: Int, nextClock: Long) {
            val properties = Array(pointerCount) { index ->
                MotionEvent.PointerProperties().apply {
                    id = index
                    toolType = MotionEvent.TOOL_TYPE_FINGER
                }
            }
            val coords = Array(pointerCount) { index ->
                MotionEvent.PointerCoords().apply {
                    x = centerX
                    // 两根手指分别在中点上下 halfSpan 处：间距恒定，间距变化不会越过 pinch 阈值，
                    // 手势层据此判定为「滚动」而不是「捏合」。
                    y = if (index == 0) pathY - halfSpan else pathY + halfSpan
                    pressure = 1f
                    size = 1f
                }
            }
            val event = MotionEvent.obtain(
                downTime, nextClock, action, pointerCount, properties, coords,
                0, 0, 1f, 1f, 0, 0, InputDevice.SOURCE_TOUCHSCREEN, 0,
            )
            pad.dispatchTouchEvent(event)
            event.recycle()
        }

        send(MotionEvent.ACTION_DOWN, 1, clock)
        clock += 16
        send(MotionEvent.ACTION_POINTER_DOWN or (1 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT), 2, clock)
        for (index in 0 until steps) {
            clock += 16
            pathY += delta
            send(MotionEvent.ACTION_MOVE, 2, clock)
        }
        clock += 16
        send(MotionEvent.ACTION_POINTER_UP or (1 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT), 2, clock)
        clock += 16
        send(MotionEvent.ACTION_UP, 1, clock)
    }
}
