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
import java.security.KeyStore
import android.util.Log
import com.nycdesk.app.crypto.IdentityState
import com.nycdesk.app.crypto.KeystoreIdentityProvider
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
 *     （双指拖动）或 `... --es gesture pinch --ei span0 300 --ei span1 600`（双指捏合 → 2.0x）。
 *
 * 2026-11-26 追加：同一台机器上 instrumented 测试也装不上去（MIUI 对 test APK 的
 * `INSTALL_FAILED_USER_RESTRICTED`，需要人在手机上点确认），设备身份那两条关键用例
 * （同一别名两次读同一指纹、删别名后重建指纹变化）只能走同一条进程内自检通道：
 * `adb shell am broadcast -a com.nycdesk.app.DEBUG_IDENTITY`，结果打在 logcat 的
 * `identity_probe ...` 行上。自检调用的就是产品里那个 `KeystoreIdentityProvider`，
 * 没有第二份实现。
 */
object DebugGestureProbe {
    const val ACTION = "com.nycdesk.app.DEBUG_GESTURE"

    fun attach(
        activity: Activity,
        padProvider: () -> InputPadView?,
        fieldProvider: () -> EditText? = { null },
        resetProvider: (() -> Unit)? = null,
        toolbarProvider: () -> View? = { null },
    ) {
        if (!isDebuggable(activity)) return
        val receiver = object : BroadcastReceiver() {
            override fun onReceive(context: Context, intent: Intent) {
                when (intent.getStringExtra("gesture")) {
                    // 双指拖动：1x 下是滚远端页面，放大后是平移本端视口（路由在会话层）。
                    // dx 走横向、dy 走纵向，两个默认值互斥：只给一个轴时另一个不许带噪声，
                    // 否则「横向拖动」会被纵向位移污染，方向问题就说不清是哪条轴。
                    "scroll" -> padProvider()?.let {
                        val dx = intent.getIntExtra("dx", 0)
                        val dy = intent.getIntExtra("dy", if (dx == 0) 300 else 0)
                        // jitter：两指间距的峰峰抖动（dp）。真人双指划动时两根手指不可能完全同步，
                        // 把「间距不动」的理想轨迹当唯一验收口径，等于跳过了用户抱怨的那一段。
                        injectTwoFingerDrag(
                            it, dx, dy,
                            intent.getIntExtra("jitter", 0),
                            intent.getIntExtra("spread", 0),
                        )
                    }
                    // 复位缩放：几何是输入路由的判据（1x 走滚轮、放大走平移），
                    // 不给出复位入口就无法在同一段会话里分别量两条路。
                    "reset" -> resetProvider?.invoke()
                    // 双指捏合：间距从 span0 张到 span1，中点不动 → 手势层定性为缩放。
                    // 验收「放大之后单指滑动仍然移光标」必须先能放大，而 adb 只发单指。
                    "pinch" -> padProvider()?.let {
                        injectPinch(
                            it,
                            intent.getIntExtra("span0", 0),
                            intent.getIntExtra("span1", 0),
                        )
                    }
                    // 工具条的真实屏幕矩形。自动化脚本要「拖到中点」，而 placeToolbar 的日志
                    // 只在位置变化时打，拿它当当前值会瞄到上一次的位置（真机上瞄空过三次）。
                    // 这里报的是控件自己量到的屏幕坐标，不是任何一方的推算。
                    "toolbar" -> toolbarProvider()?.let { v ->
                        val loc = IntArray(2)
                        v.getLocationOnScreen(loc)
                        Log.i(
                            "NYCDESK",
                            "probe_toolbar_rect=${loc[0]},${loc[1]},${v.width}x${v.height}",
                        )
                    }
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

        // 身份自检用独立 action：它不该和手势注入共用一条广播（一个发手势的脚本
        // 不应该顺手把身份删了重建）。
        val identityReceiver = object : BroadcastReceiver() {
            override fun onReceive(context: Context, intent: Intent) {
                DebugIdentityProbe.run()
            }
        }
        @Suppress("UnspecifiedRegisterReceiverFlag")
        activity.registerReceiver(identityReceiver, IntentFilter(DebugIdentityProbe.ACTION))
    }

    private fun isDebuggable(context: Context): Boolean =
        (context.applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE) != 0

    /**
     * 双指平移：两指同时沿 (dx, dy) 移动，中点位移超过拖动阈值后由手势层定性为
     * 「双指滚动」（1x）或「双指平移」（放大，见会话层的路由）。
     *
     * 两指始终**上下**分开 height/4：横向拖动时它们的间距不变，捏合判据只看间距，
     * 所以横向拖不会被误判成缩放。
     */
    private fun injectTwoFingerDrag(
        pad: InputPadView,
        dx: Int,
        dy: Int,
        spanJitterDp: Int = 0,
        spreadDp: Int = 0,
    ) {
        val width = pad.width
        val height = pad.height

        if (width <= 0 || height <= 0) return
        val centerX = width / 2f
        val centerY = height / 2f
        val halfSpan = height / 4f
        // 间距抖动按「半程」增量给：两根手指对称外扩/内收 jitter，间距就变化 2j（= spanJitterDp dp）。
        val jitterHalf = spanJitterDp * pad.resources.displayMetrics.density / 2f
        // spread 是**单调**张开的总量（dp）：真人横划时两根手指常常是一路慢慢分开，
        // 而不是每帧来回摆。要复现「间距涨得比中点快」这个让旧判据误判成缩放的形态，
        // 只能靠这一项（jitter 是围绕初值的摆动，均值不变）。
        val spreadHalf = spreadDp * pad.resources.displayMetrics.density / 2f
        var halfNow = halfSpan
        val step = 8f
        val totalDx = dx.toFloat()
        val totalDy = dy.toFloat()
        val distance = kotlin.math.hypot(totalDx, totalDy)
        val steps = (distance / step).toInt().coerceAtLeast(1)
        val deltaX = totalDx / steps
        val deltaY = totalDy / steps

        var clock = SystemClock.uptimeMillis()
        val downTime = clock
        // 名字不能叫 y：在 PointerCoords 的 apply 块里，裸写 y 会解析成
        // PointerCoords.y（接收者成员优先于外层局部变量），于是 x 对、y 恒为 0，
        // 手势永远没有位移 —— 滚轮一个 notch 都发不出来（踩过一次）。
        var pathX = centerX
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
                    x = pathX
                    // 两根手指对称分布在中点上下 halfNow 处：中点因此不受抖动影响，
                    // 抖的只有间距（真人横划时正是这个形态）。jitter=0 时间距恒定。
                    y = if (index == 0) pathY - halfNow else pathY + halfNow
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
            pathX += deltaX
            pathY += deltaY
            // 抖动逐帧换向（±jitterHalf）：间距围绕初值来回摆，模拟两根手指不同步；
            // spread 则随进度单调累加，模拟手掌自然张开。
            val jitter = if (jitterHalf == 0f) 0f else if (index % 2 == 0) jitterHalf else -jitterHalf
            halfNow = halfSpan + spreadHalf * (index + 1) / steps + jitter
            send(MotionEvent.ACTION_MOVE, 2, clock)
        }
        clock += 16
        send(MotionEvent.ACTION_POINTER_UP or (1 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT), 2, clock)
        clock += 16
        send(MotionEvent.ACTION_UP, 1, clock)
    }

    /**
     * 双指捏合：两指沿竖直方向对称张开，中点固定，间距从 span0 张到 span1。
     *
     * 中点不动是有意的：中点位移与间距变化同时越过阈值时手势层按捏合处理，
     * 但两者都不越阈值时手势会一直停在「未定性」。这里让位移恒为 0，判据只剩间距。
     *
     * span0/span1 传 0 时按屏幕高度取默认值（h/8 → h/4，正好 2 倍 → 2.0x）。
     */
    private fun injectPinch(pad: InputPadView, span0Px: Int, span1Px: Int) {
        val width = pad.width
        val height = pad.height
        if (width <= 0 || height <= 0) return
        val centerX = width / 2f
        val centerY = height / 2f
        val start = if (span0Px > 0) span0Px.toFloat() else height / 8f
        val end = if (span1Px > 0) span1Px.toFloat() else height / 4f
        val step = 8f
        val steps = (kotlin.math.abs(end - start) / step).toInt().coerceAtLeast(1)
        val delta = (end - start) / steps
        var span = start

        var clock = SystemClock.uptimeMillis()
        val downTime = clock

        fun send(action: Int, pointerCount: Int, spanPx: Float, nextClock: Long) {
            val properties = Array(pointerCount) { index ->
                MotionEvent.PointerProperties().apply {
                    id = index
                    toolType = MotionEvent.TOOL_TYPE_FINGER
                }
            }
            val coords = Array(pointerCount) { index ->
                MotionEvent.PointerCoords().apply {
                    x = centerX
                    y = if (pointerCount == 1) centerY
                    else if (index == 0) centerY - spanPx / 2f else centerY + spanPx / 2f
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

        send(MotionEvent.ACTION_DOWN, 1, start, clock)
        clock += 16
        send(MotionEvent.ACTION_POINTER_DOWN or (1 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT), 2, span, clock)
        for (index in 0 until steps) {
            clock += 16
            span += delta
            send(MotionEvent.ACTION_MOVE, 2, span, clock)
        }
        clock += 16
        send(MotionEvent.ACTION_POINTER_UP or (1 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT), 2, span, clock)
        clock += 16
        send(MotionEvent.ACTION_UP, 1, span, clock)
    }
}

/**
 * 设备身份自检（**只在可调试构建里注册**）：把设计稿 §7 的两条 Keystore 验收项
 * 在产品同一条实现上跑一遍，结果打 logcat。
 *
 * 为什么不写成 instrumented 测试：本机（MIUI）拒绝安装 test APK
 * （`INSTALL_FAILED_USER_RESTRICTED`），androidTest 一条也起不来——与本文件顶部
 * 双指手势那段是同一个原因、同一个规避方式。
 *
 * 输出形如 `identity_probe same_fingerprint=PASS`，脚本按 PASS/FAIL 断言即可。
 */
object DebugIdentityProbe {
    const val ACTION = "com.nycdesk.app.DEBUG_IDENTITY"
    private const val TAG = "NycDeskIdentity"
    private const val LABEL = "identity_probe"
    // 专用别名：不与产品别名（KeystoreIdentityProvider.DEFAULT_ALIAS）共用，
    // 自检里那次 deleteEntry 绝不能碰用户真实身份。
    private const val TEST_ALIAS = "nycdesk.debug.identity.ec.p256"

    fun run() {
        val store = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
        store.deleteEntry(TEST_ALIAS)
        val provider = KeystoreIdentityProvider(TEST_ALIAS)
        try {
            val before = provider.loadOrCreate()
            if (before !is IdentityState.Ready) {
                report("ready", false, "首次生成失败：${(before as IdentityState.Absent).reason}")
                return
            }
            report("ready", true, "fingerprint=${before.identity.shortFingerprint}")

            val again = provider.loadOrCreate()
            val same = again is IdentityState.Ready &&
                again.identity.fingerprintHex == before.identity.fingerprintHex
            report("same_fingerprint", same, "第二次读取应与首次一致")

            val spki = before.identity.publicKeySpki
            val spkiOk = spki.size == 91 && spki[0] == 0x30.toByte() && spki[1] == 0x59.toByte()
            report("spki_p256", spkiOk, "len=${spki.size}")

            // 私钥不可导出：Keystore 里非对称私钥没有编码形式。
            val exportable = store.getKey(TEST_ALIAS, null).encoded
            report("private_not_exportable", exportable == null, "encoded=${exportable?.size}")

            // 身份丢失是可见事件：删掉别名后必须得到**不同**的指纹。
            store.deleteEntry(TEST_ALIAS)
            val regenerated = provider.loadOrCreate()
            val rotated = regenerated is IdentityState.Ready &&
                regenerated.identity.fingerprintHex != before.identity.fingerprintHex
            report("regenerate_rotates_fingerprint", rotated, "删别名后应换身份")
        } finally {
            store.deleteEntry(TEST_ALIAS)
        }
    }

    private fun report(case: String, ok: Boolean, detail: String) {
        val line = "$LABEL $case=" + (if (ok) "PASS" else "FAIL") + " $detail"
        if (ok) Log.i(TAG, line) else Log.e(TAG, line)
    }
}
