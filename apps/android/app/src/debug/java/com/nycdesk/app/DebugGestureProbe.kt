package com.nycdesk.app

import android.app.Activity
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.ApplicationInfo
import android.os.Build
import android.os.SystemClock
import android.view.InputDevice
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.widget.EditText
import android.widget.TextView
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

    /**
     * 验收 A/B 用的旁路：关掉「手势期间本地变换」（L1），量它到底贡献了多少。
     *
     * 只在可调试构建里能被置位（唯一写点就是本类的广播处理，而 [attach] 在 release 构建里
     * 一进来就返回）。产品路径没有这个开关 —— 它不是「默认关闭的坏路径」，
     * 而是「量一条路径值不值得存在」的量具，量完就没人碰它。
     */
    @Volatile
    var localTransformOff: Boolean = false
        private set

    /**
     * 「发送」探针动作要点的那个控件（COL-265：`type` 只改本地草稿，要再点一次发送）。
     *
     * 不进 [attach] 的参数表：那条签名已经 10 个参数、再添一个就触发 detekt 的
     * LongParameterList，而这里只需要一个「用户点发送」的等价动作。
     */
    @Volatile
    private var sendAction: (() -> Unit)? = null

    /** 由会话页在装配面板时绑定（release 源集里没有这条路径）。 */
    fun bindSend(action: () -> Unit) {
        sendAction = action
    }

    fun attach(
        activity: Activity,
        padProvider: () -> InputPadView?,
        fieldProvider: () -> EditText? = { null },
        resetProvider: (() -> Unit)? = null,
        toolbarProvider: () -> View? = { null },
        chipProvider: () -> View? = { null },
        panelProvider: () -> View? = { null },
        zoomProvider: ((String) -> Unit)? = null,
        sensitivityProvider: ((Int) -> Unit)? = null,
        statsProvider: (() -> String)? = null,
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
                            intent.getIntExtra("step", 8).toFloat(),
                            intent.getIntExtra("dt", 16).toLong(),
                        )
                        reportDiag(it, "scroll")
                    }
                    // 带真实噪声的双指拖动：两根手指**各自独立**抖动（±jitter_mm 毫米）、
                    // 间距另加 drift_dp 峰峰的缓慢漂移、中点匀速走 dy。60Hz 真实节奏。
                    // 与 JVM 夹具（TouchGestureTrackerTest.noisyTwoFingerDrag）同一套噪声模型，
                    // 这样「单测绿」与「真机绿」说的是同一件事。
                    "noisy" -> padProvider()?.let {
                        injectNoisyDrag(
                            it,
                            intent.getIntExtra("dx", 0),
                            intent.getIntExtra("dy", 600),
                            intent.getIntExtra("jitter_mm", 2).toFloat(),
                            intent.getIntExtra("drift_dp", 8).toFloat(),
                            intent.getIntExtra("frames", 40),
                            // phase 挪一下两指噪声的相位：同一套噪声模型的不同「实现」，
                            // 验收要的是分布（12 次里有几次判成缩放），不是某一次的运气。
                            intent.getFloatExtra("phase", 0f),
                        )
                        reportDiag(it, "noisy")
                    }
                    // 单指拖动（可选「按住不动」）：边缘自动平移只能用单指测 —— 双指手势
                    // 根本不上报指尖位置，而边缘跟随的判据就是指尖进了带子还在往外推。
                    // hold_ms 是**真实的墙钟时间**：边缘自动平移靠的是「指尖停在带子里、
                    // 每帧还有新的 move 上报」这两个条件同时成立。一次性把 move 全灌进去再抬手
                    // 用的是假时钟，帧回调还没来得及跑就已经没手指了 —— 那样测不出平移。
                    "drag" -> padProvider()?.let {
                        injectSingleDrag(
                            it,
                            intent.getIntExtra("dx", 0),
                            intent.getIntExtra("dy", 0),
                            intent.getIntExtra("frames", 20),
                            intent.getIntExtra("hold_ms", 0),
                        ) { reportDiag(it, "drag") }
                    }
                    // 复位缩放：几何是输入路由的判据（1x 走滚轮、放大后走平移），
                    // 不给出复位入口就无法在同一段会话里分别量两条路。
                    // 双击：两下点按落在 300ms 窗口内、同一处。它是本地缩放（1x↔2x）的唯一入口，
                    // 而 adb 发不出「两下都在窗口内」这种时序 —— 只能进程内造。
                    // dy：第二下按下之后**不抬手**继续上下拖 = 连续缩放（负值向上拖 = 放大）。
                    // 纯双击时 dy=0，走的是同一段代码，只是中间没有位移。
                    "doubletap" -> padProvider()?.let {
                        injectDoubleTap(
                            it,
                            intent.getIntExtra("x", 0),
                            intent.getIntExtra("y", 0),
                            intent.getIntExtra("gap_ms", 100),
                            intent.getIntExtra("dy", 0),
                            intent.getIntExtra("frames", 15),
                        )
                    }
                    // 缩放胶囊的**真实读数与矩形**：瓣囊是「当前倍数」的唯一常驻证据，
                    // 也是回 1x 的入口。它挂在画面上而不是工具条里（工具条会随定位点跑）。
                    "chip" -> chipProvider()?.let { v ->
                        val loc = IntArray(2)
                        v.getLocationOnScreen(loc)
                        val label = (v as? TextView)?.text?.toString() ?: ""
                        Log.i(
                            "NYCDESK",
                            "probe_chip text=$label rect=${loc[0]},${loc[1]},${v.width}x${v.height}" +
                                " visibility=${if (v.visibility == View.VISIBLE) "visible" else "gone"}" +
                                " alpha=${String.format(java.util.Locale.US, "%.2f", v.alpha)}",
                        )
                    }
                    // 四指轻触 = 中键单击：四指落下、原地全抬（阈值内）。
                    // adb 只能发单指，而这条判据的两个量（时长、中点位移）都要求四根真手指，
                    // 所以只能在进程内造 MotionEvent —— 进 View 之后走的手势判定与归一化
                    // 与真人手指完全同一条。
                    "fourfingertap" -> padProvider()?.let {
                        injectFourFingerTap(
                            it,
                            intent.getIntExtra("x", 0),
                            intent.getIntExtra("y", 0),
                            intent.getIntExtra("hold_ms", 40),
                        )
                        reportDiag(it, "fourfingertap")
                    }
                    // 鼠标面板的真实屏幕矩形与各按钮矩形：自动化要把面板拖到别处、
                    // 要点面板上的锁存按钮，而 uiautomator 在 30fps 视频下取不到 idle state。
                    "panel" -> panelProvider()?.let { v ->
                        dumpView(v, "panel")
                    }
                    // 四指拖动 = 滚轮的**无歧义**通道：四指中点位移走同一套
                    // 「40dp 一格 + 速度自适应 + 惯性 + 单轴优先」，间距变化一律忽略。
                    "fourfinger" -> padProvider()?.let {
                        injectFourFingerDrag(
                            it,
                            intent.getIntExtra("dx", 0),
                            intent.getIntExtra("dy", 300),
                            intent.getIntExtra("frames", 30),
                            intent.getIntExtra("span_drift", 0),
                        ) { reportDiag(it, "fourfinger") }
                    }
                    // L1 旁路开关（只给验收 A/B）：off=true 时手势期间不重排画面，
                    // 也就是「本地变换存在之前」的行为。
                    "local" -> {
                        localTransformOff = intent.getBooleanExtra("off", true)
                        Log.i("NYCDESK", "probe_local off=$localTransformOff")
                    }
                    // 缩放档位：fit（适应屏幕）/ actual（100%）/ in / out。
                    "zoom" -> zoomProvider?.invoke(intent.getStringExtra("value") ?: "")
                    // 滚轮灵敏度（百分比：100 = 1.0×）。
                    "sens" -> sensitivityProvider?.invoke(intent.getIntExtra("value", 100))
                    // 会话发包计数：导航模式「一个鼠标事件都不发」只能靠这个差值证明。
                    "stats" -> statsProvider?.let { Log.i("NYCDESK", "probe_stats ${it()}") }
                    "reset" -> resetProvider?.invoke()
                    // 双指捏合：间距从 span0 张到 span1，中点不动 → 手势层定性为缩放。
                    // 验收「放大之后单指滑动仍然移光标」必须先能放大，而 adb 只发单指。
                    "pinch" -> padProvider()?.let {
                        injectPinch(
                            it,
                            intent.getIntExtra("span0", 0),
                            intent.getIntExtra("span1", 0),
                        )
                        reportDiag(it, "pinch")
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
                    // 工具条上每个按钮的**文字与屏幕矩形**：真机 30fps 视频下 `uiautomator dump`
                    // 必然取不到 idle state（实测 ERROR: could not get idle state），
                    // 自动化要点「旋转」「锁定」只能靠控件自己报坐标。
                    "buttons" -> toolbarProvider()?.let { bar ->
                        val loc = IntArray(2)
                        bar.getLocationOnScreen(loc)
                        Log.i("NYCDESK", "probe_toolbar=${loc[0]},${loc[1]},${bar.width}x${bar.height}")
                        dumpView(bar, "toolbar")
                    }
                    "clear" -> fieldProvider()?.let { field ->
                        activity.runOnUiThread { field.setText("") }
                    }
                    // 只把**字符**塞进键盘面板的输入框：TextWatcher → 本地草稿，这一整条
                    // 产品链路是真的（COL-265 起草稿不再自动发包，要再发一次 "send" 探针动作）。
                    // 被替换的只有「用户的手指 / 系统输入法」这一段——MIUI + 搜狗把整串字母留在
                    // 组合态，`adb shell input text` 又在这个 ROM 上随机丢字符，用它们测等于在测输入法。
                    "type" -> fieldProvider()?.let { field ->
                        val text = intent.getStringExtra("text") ?: return
                        activity.runOnUiThread {
                            field.requestFocus()
                            field.append(text)
                        }
                    }
                    // COL-265：`type` 只改本地草稿（键盘面板不再逐字符发送），要真的打到远端
                    // 必须再点一次「发送」——这里点的是那颗按钮本身，走的还是产品路径。
                    "send" -> activity.runOnUiThread { sendAction?.invoke() }
                }
            }
        }
        // targetSdk 34 上动态注册的接收者默认**不对外**：`adb shell am broadcast` 来自 shell（另一个 UID），
        // 会被静默丢掉（记录里一个 receiver 都没有，日志一片空白 —— 2026-11-28 实测踩过）。
        // 这里显式 RECEIVER_EXPORTED，把「调试通道能被 adb 触发」这件事写死；release 构建根本走不到这里。
        registerExported(activity, receiver, ACTION)

        // 身份自检用独立 action：它不该和手势注入共用一条广播（一个发手势的脚本
        // 不应该顺手把身份删了重建）。
        val identityReceiver = object : BroadcastReceiver() {
            override fun onReceive(context: Context, intent: Intent) {
                DebugIdentityProbe.run()
            }
        }
        registerExported(activity, identityReceiver, DebugIdentityProbe.ACTION)
    }

    /** API 33 起动态注册必须声明是否对外；更老的版本没有这个参数。 */
    private fun registerExported(activity: Activity, receiver: BroadcastReceiver, action: String) {
        val filter = IntentFilter(action)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            activity.registerReceiver(receiver, filter, Context.RECEIVER_EXPORTED)
        } else {
            @Suppress("UnspecifiedRegisterReceiverFlag")
            activity.registerReceiver(receiver, filter)
        }
    }

    /**
     * 把一块控件树连同屏幕矩形打进日志：真机 30fps 视频下 `uiautomator dump` 取不到 idle
     * state（实测 ERROR: could not get idle state），自动化要点某个按钮只能靠控件自己报坐标。
     *
     * 递归两层就够：这些浮动块都是「一块 + 若干行 + 每行若干按钮」的形状。
     */
    private fun dumpView(root: View, label: String) {
        val loc = IntArray(2)
        root.getLocationOnScreen(loc)
        Log.i(
            "NYCDESK",
            "probe_$label=${loc[0]},${loc[1]},${root.width}x${root.height} " +
                "visibility=${if (root.visibility == View.VISIBLE) "visible" else "gone"}",
        )
        fun dump(container: ViewGroup, prefix: String) {
            for (index in 0 until container.childCount) {
                val child = container.getChildAt(index)
                val at = IntArray(2)
                child.getLocationOnScreen(at)
                val text = (child as? TextView)?.text?.toString() ?: ""
                val state = if (child.visibility == View.VISIBLE) "" else "gone"
                Log.i(
                    "NYCDESK",
                    "probe_button#$prefix$index text=$text rect=${at[0]},${at[1]}," +
                        "${child.width}x${child.height} $state",
                )
                if (child is ViewGroup) dump(child, "$prefix$index.")
            }
        }
        (root as? ViewGroup)?.let { dump(it, label + ".") }
    }

    /** 注入结束后把判定现场打一行日志：验收脚本按 verdict / 格数断言，不用截图数格子。 */
    private fun reportDiag(pad: InputPadView, tag: String) {
        Log.i("NYCDESK", "probe_gesture=$tag ${pad.currentDiag().summary()}")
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
        stepPx: Float = 8f,
        frameMs: Long = 16L,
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
        // 步长与帧间隔一起决定**瞬时速度**（滚轮手感自适应按速度换算步长），所以两者都要能调。
        val step = stepPx.coerceAtLeast(1f)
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
        clock += frameMs
        send(MotionEvent.ACTION_POINTER_DOWN or (1 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT), 2, clock)
        for (index in 0 until steps) {
            clock += frameMs
            pathX += deltaX
            pathY += deltaY
            // 抖动逐帧换向（±jitterHalf）：间距围绕初值来回摆，模拟两根手指不同步；
            // spread 则随进度单调累加，模拟手掌自然张开。
            val jitter = if (jitterHalf == 0f) 0f else if (index % 2 == 0) jitterHalf else -jitterHalf
            halfNow = halfSpan + spreadHalf * (index + 1) / steps + jitter
            send(MotionEvent.ACTION_MOVE, 2, clock)
        }
        clock += frameMs
        send(MotionEvent.ACTION_POINTER_UP or (1 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT), 2, clock)
        clock += frameMs
        send(MotionEvent.ACTION_UP, 1, clock)
    }

    /**
     * 单指拖动：从画面中心线性走到 center+(dx,dy)，然后（可选）按住不动 [holdMs]。
     *
     * 「按住」那一段每帧带 ±1px 抖动：真人手指不会真的绝对静止，而边缘自动平移正是靠
     * 「还有没有新的指尖上报」判断手指有没有停下 —— 绝对静止的夹具会把这项功能测死。
     */
    private fun injectSingleDrag(
        pad: InputPadView,
        dx: Int,
        dy: Int,
        frames: Int,
        holdMs: Int,
        onDone: () -> Unit,
    ) {
        val width = pad.width
        val height = pad.height
        if (width <= 0 || height <= 0) return
        val startX = width / 2f
        val startY = height / 2f
        val count = frames.coerceAtLeast(1)
        var clock = SystemClock.uptimeMillis()
        val downTime = clock

        fun send(action: Int, x: Float, y: Float, nextClock: Long) {
            val properties = arrayOf(MotionEvent.PointerProperties().apply {
                id = 0
                toolType = MotionEvent.TOOL_TYPE_FINGER
            })
            val coords = arrayOf(MotionEvent.PointerCoords().apply {
                this.x = x
                this.y = y
                pressure = 1f
                size = 1f
            })
            val event = MotionEvent.obtain(
                downTime, nextClock, action, 1, properties, coords,
                0, 0, 1f, 1f, 0, 0, InputDevice.SOURCE_TOUCHSCREEN, 0,
            )
            pad.dispatchTouchEvent(event)
            event.recycle()
        }

        send(MotionEvent.ACTION_DOWN, startX, startY, clock)
        var x = startX
        var y = startY
        for (i in 1..count) {
            clock += 16L
            x = startX + dx.toFloat() * i / count
            y = startY + dy.toFloat() * i / count
            send(MotionEvent.ACTION_MOVE, x, y, clock)
        }
        if (holdMs <= 0) {
            clock += 16L
            send(MotionEvent.ACTION_UP, x, y, clock)
            onDone()
            return
        }
        // 按住：每 16ms 一条 ±1px 的 move，持续 holdMs 墙钟毫秒后才抬手。
        // ±1px 是「手指还在」的最小信号：真手指停住时面板照样持续上报，而坐标不动就
        // 够不上拖动阈值，也不会把光标推出边缘带。
        val until = SystemClock.uptimeMillis() + holdMs
        var tick = 0
        val hold = object : Runnable {
            override fun run() {
                val now = SystemClock.uptimeMillis()
                if (now >= until) {
                    send(MotionEvent.ACTION_UP, x, y, now)
                    onDone()
                    return
                }
                tick++
                send(MotionEvent.ACTION_MOVE, x + if (tick % 2 == 0) 1f else 0f, y, now)
                pad.postDelayed(this, 16L)
            }
        }
        pad.postDelayed(hold, 16L)
    }

    /**
     * 带真实噪声的双指拖动（60Hz）：两根手指各自独立抖动、间距缓慢漂移、中点匀速。
     *
     * 为什么非要有这条：[injectTwoFingerDrag] 让两指严格对称、间距恒定，判据永远不会被
     * 「间距」抢走，于是旧夹具 20/20 判滚动 —— 而用户真手一划就是滚不动。噪声的形状
     * （幅度、频率、两指是否同相）决定仲裁会不会在头几帧锁成缩放，必须在真机的输入面上量。
     */
    private fun injectNoisyDrag(
        pad: InputPadView,
        dx: Int,
        dy: Int,
        jitterMm: Float,
        driftDp: Float,
        frames: Int,
        phase: Float = 0f,
    ) {
        val width = pad.width
        val height = pad.height
        if (width <= 0 || height <= 0) return
        val density = pad.resources.displayMetrics.density
        // 1mm ≈ 6.299dp（1dp = 1/160 英寸）；换算成像素才与 View 坐标同单位。
        val mmPx = jitterMm * 6.299f * density
        val halfSpan = height / 4f
        val cx = width / 2f
        val cy = height / 2f
        val count = frames.coerceAtLeast(2)

        var clock = SystemClock.uptimeMillis()
        val downTime = clock

        fun send(action: Int, pointerCount: Int, x: Float, yA: Float, yB: Float, nextClock: Long) {
            val properties = Array(pointerCount) { index ->
                MotionEvent.PointerProperties().apply {
                    id = index
                    toolType = MotionEvent.TOOL_TYPE_FINGER
                }
            }
            val coords = Array(pointerCount) { index ->
                MotionEvent.PointerCoords().apply {
                    this.x = x
                    this.y = if (pointerCount == 1 || index == 0) yA else yB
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

        send(MotionEvent.ACTION_DOWN, 1, cx, cy - halfSpan, cy + halfSpan, clock)
        clock += 90L   // 第二根手指晚 ~90ms 落下：真人两只手不可能同时到
        send(MotionEvent.ACTION_POINTER_DOWN or (1 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT), 2, cx, cy - halfSpan, cy + halfSpan, clock)

        for (i in 1..count) {
            clock += 16L
            val p = i.toFloat()
            // 与 JVM 夹具同一组频率/相位：两根手指独立抖，幅度是正弦峰值。
            val nA = (kotlin.math.sin(p * 0.55f + phase) * 0.6f +
                kotlin.math.sin(p * 1.7f + 1.3f + phase) * 0.4f) * mmPx
            val nB = (kotlin.math.sin(p * 0.47f + 2.1f + phase * 1.3f) * 0.6f +
                kotlin.math.sin(p * 1.9f + phase * 0.7f) * 0.4f) * mmPx
            val drift = kotlin.math.sin(p * 0.12f) * driftDp / 2f * density
            val midY = cy + dy.toFloat() * i / count
            val midX = cx + dx.toFloat() * i / count
            send(MotionEvent.ACTION_MOVE, 2, midX + (nA + nB) * 0.15f, midY - halfSpan + nA + drift, midY + halfSpan + nB + drift, clock)
        }
        send(MotionEvent.ACTION_POINTER_UP or (1 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT), 2, cx, cy + dy - halfSpan, cy + dy + halfSpan, clock)
        clock += 16L
        send(MotionEvent.ACTION_UP, 1, cx, cy + dy - halfSpan, cy + dy, clock)
    }

    /**
     * 双指捏合：两指沿竖直方向对称张开，中点固定，间距从 span0 张到 span1。
     *
     * 中点不动是有意的：中点位移与间距变化同时越过阈值时手势层按捏合处理，
     * 但两者都不越阈值时手势会一直停在「未定性」。这里让位移恒为 0，判据只剩间距。
     *
     * span0/span1 传 0 时按屏幕高度取默认值（h/8 → h/4，正好 2 倍 → 2.0x）。
     */
    /**
     * 双击：同一处按两下，两下之间的抬起→按下间隔 [gapMs]（默认 100ms，必须小于手势层的 300ms 窗口）。
     *
     * 每一对 down/up 自成一次点按，第二下的 down 才会被手势层认成双击 —— 所以这里刻意
     * 用两段独立的 downTime，跟真人手指一样。
     */
    private fun injectDoubleTap(
        pad: InputPadView,
        xPx: Int,
        yPx: Int,
        gapMs: Int,
        dyPx: Int,
        frames: Int,
    ) {
        val width = pad.width
        val height = pad.height
        if (width <= 0 || height <= 0) return
        val x = if (xPx > 0) xPx.toFloat() else width / 2f
        val y = if (yPx > 0) yPx.toFloat() else height / 2f
        val gap = gapMs.coerceIn(16, 280).toLong()
        var clock = SystemClock.uptimeMillis()

        fun tap(holdMove: Boolean) {
            val downTime = clock
            fun send(action: Int, nextClock: Long, atY: Float = y) {
                val properties = arrayOf(MotionEvent.PointerProperties().apply {
                    id = 0
                    toolType = MotionEvent.TOOL_TYPE_FINGER
                })
                val coords = arrayOf(MotionEvent.PointerCoords().apply {
                    this.x = x
                    this.y = atY
                    pressure = 1f
                    size = 1f
                })
                val event = MotionEvent.obtain(
                    downTime, nextClock, action, 1, properties, coords,
                    0, 0, 1f, 1f, 0, 0, InputDevice.SOURCE_TOUCHSCREEN, 0,
                )
                pad.dispatchTouchEvent(event)
                event.recycle()
            }
            send(MotionEvent.ACTION_DOWN, clock)
            clock += 16L
            if (holdMove && dyPx != 0) {
                val count = frames.coerceAtLeast(1)
                for (i in 1..count) {
                    clock += 16L
                    send(MotionEvent.ACTION_MOVE, clock, y + dyPx.toFloat() * i / count)
                }
            }
            clock += 16L
            send(MotionEvent.ACTION_UP, clock, if (holdMove) y + dyPx else y)
        }

        tap(holdMove = false)
        clock += gap
        tap(holdMove = true)
    }

    /**
     * 四指轻触：四指在画面中心竖排落下，原地停 [holdMs] 后逐根抬起。
     *
     * 两个判据都要真实：**时长**从第四指落下算起（<400ms 才算轻触），**中点位移**为 0
     * （不能靠「反正没动」假定，事件序列里确实没有一条 MOVE）。
     * 四指排成一条竖线是为了让中点正好落在 centerX/centerY —— 中键的落点断言才有确定值。
     */
    private fun injectFourFingerTap(pad: InputPadView, xPx: Int, yPx: Int, holdMs: Int) {
        val width = pad.width
        val height = pad.height
        if (width <= 0 || height <= 0) return
        val centerX = if (xPx > 0) xPx.toFloat() else width / 2f
        val centerY = if (yPx > 0) yPx.toFloat() else height / 2f
        val span = height / 8f
        var clock = SystemClock.uptimeMillis()
        val downTime = clock

        fun send(action: Int, pointerCount: Int, nextClock: Long) {
            val properties = Array(pointerCount) { index ->
                MotionEvent.PointerProperties().apply {
                    id = index
                    toolType = MotionEvent.TOOL_TYPE_FINGER
                }
            }
            val coords = Array(pointerCount) { index ->
                MotionEvent.PointerCoords().apply {
                    this.x = centerX
                    // 纵向等距排开，质心正好落在 centerY（与四指拖动同一套排布）。
                    this.y = centerY + span * (index - (pointerCount - 1) / 2f)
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
        clock += 16
        send(MotionEvent.ACTION_POINTER_DOWN or (2 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT), 3, clock)
        clock += 16
        send(MotionEvent.ACTION_POINTER_DOWN or (3 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT), 4, clock)
        clock += holdMs.coerceAtLeast(0)
        clock += 16
        send(MotionEvent.ACTION_POINTER_UP or (3 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT), 4, clock)
        clock += 16
        send(MotionEvent.ACTION_POINTER_UP or (2 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT), 3, clock)
        clock += 16
        send(MotionEvent.ACTION_POINTER_UP or (1 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT), 2, clock)
        clock += 16
        send(MotionEvent.ACTION_UP, 1, clock)
    }

    /**
     * 四指拖动：四指中点沿 (dx, dy) 匀速走 [frames] 帧，间距同时按 [spanDriftPx] 匀速漂移。
     *
     * 为什么两件事要一起注入：四指通道的**卖点**就是「间距怎么变都不影响滚动」，
     * 只测中点等于把这条通道最想解决的问题跳过去了。默认漂移 0 是纯平移，
     * 给正值就是「四指一边张开一边划」——真机上最容易被误判成捏合的那种动作。
     */
    private fun injectFourFingerDrag(
        pad: InputPadView,
        dx: Int,
        dy: Int,
        frames: Int,
        spanDriftPx: Int,
        onLive: () -> Unit,
    ) {
        val width = pad.width
        val height = pad.height
        if (width <= 0 || height <= 0) return
        val centerX = width / 2f
        val centerY = height / 2f
        // 四指排成一条竖线：间距 120px 起步，落在同一列上，中点就是 centerX/centerY。
        var span = height / 8f
        val count = frames.coerceAtLeast(1)
        var clock = SystemClock.uptimeMillis()
        val downTime = clock

        fun send(action: Int, pointerCount: Int, midX: Float, midY: Float, spanPx: Float, nextClock: Long) {
            val properties = Array(pointerCount) { index ->
                MotionEvent.PointerProperties().apply {
                    id = index
                    toolType = MotionEvent.TOOL_TYPE_FINGER
                }
            }
            val coords = Array(pointerCount) { index ->
                MotionEvent.PointerCoords().apply {
                    // 纵向等距排开，质心正好落在 midY。
                    x = midX
                    y = midY + spanPx * (index - (pointerCount - 1) / 2f)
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

        send(MotionEvent.ACTION_DOWN, 1, centerX, centerY, span, clock)
        clock += 16
        send(
            MotionEvent.ACTION_POINTER_DOWN or (1 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT),
            2, centerX, centerY, span, clock,
        )
        clock += 16
        send(
            MotionEvent.ACTION_POINTER_DOWN or (2 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT),
            3, centerX, centerY, span, clock,
        )
        clock += 16
        send(
            MotionEvent.ACTION_POINTER_DOWN or (3 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT),
            4, centerX, centerY, span, clock,
        )
        val drift = spanDriftPx.toFloat()
        for (i in 1..count) {
            clock += 16
            send(
                MotionEvent.ACTION_MOVE, 4,
                centerX + dx.toFloat() * i / count,
                centerY + dy.toFloat() * i / count,
                span + drift * i / count,
                clock,
            )
        }
        // 抬手指之前先报一次：四指通道的现场（通道=四指、触点=4、判定=滚动、格数）
        // 只有手势进行中才看得到，抬手之后诊断层又回到「空」。
        onLive()
        clock += 16
        send(
            MotionEvent.ACTION_POINTER_UP or (3 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT),
            4, centerX + dx, centerY + dy, span + drift, clock,
        )
        clock += 16
        send(MotionEvent.ACTION_UP, 1, centerX + dx, centerY + dy, span + drift, clock)
    }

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
