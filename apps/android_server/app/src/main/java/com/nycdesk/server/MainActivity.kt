package com.nycdesk.server

import android.Manifest
import android.app.Activity
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Color
import android.graphics.Typeface
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.PowerManager
import android.provider.Settings
import android.text.InputType
import android.view.Gravity
import android.view.View
import android.widget.Button
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import com.nycdesk.server.core.NetworkAddresses
import com.nycdesk.server.core.PlatformCompat
import com.nycdesk.server.core.RelayAdvertisement
import com.nycdesk.server.core.ServerPorts
import com.nycdesk.server.core.ServerState
import com.nycdesk.server.core.UpdateFlow
import com.nycdesk.server.core.UpdateOutcome
import com.nycdesk.server.core.UpdateTexts

/**
 * 手机端服务器的界面。
 *
 * 界面上只摆「用户必须知道」的四件事：**它现在活着吗**、**别人该连哪个地址**、
 * **客户端要填的指纹是哪一串**、**为什么连不进来**（蜂窝 CGNAT）。其余（端口、日志）
 * 是排查用的，放在下面。
 *
 * 全部用代码建视图而不是 XML：这个界面没有需要预览或多语言复用的布局，一份代码比
 * 布局 + id + findViewById 三段更容易跟上「界面上有什么」。
 */
class MainActivity : Activity() {

    private val handler = Handler(Looper.getMainLooper())

    private lateinit var stateText: TextView
    private lateinit var componentsText: TextView
    private lateinit var uptimeText: TextView
    private lateinit var errorText: TextView
    private lateinit var addressList: LinearLayout
    private lateinit var addressHint: TextView
    private var addressKey: String = ""
    private lateinit var warningText: TextView
    private lateinit var pinText: TextView
    private lateinit var noteText: TextView
    private lateinit var logText: TextView
    private lateinit var logScroll: ScrollView
    private lateinit var startButton: Button
    private lateinit var stopButton: Button
    private lateinit var batteryButton: Button
    private lateinit var advertiseField: EditText
    private lateinit var relayText: TextView
    private lateinit var selfCheckButton: Button
    private lateinit var selfCheckText: TextView
    private lateinit var updateField: EditText
    private lateinit var updateButton: Button
    private lateinit var updateText: TextView
    private lateinit var entryField: EditText
    private lateinit var signalingField: EditText
    private lateinit var relayField: EditText
    private lateinit var stunField: EditText

    private val ticker = object : Runnable {
        override fun run() {
            render()
            handler.postDelayed(this, REFRESH_MS)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        ServerRuntime.init(this)
        setContentView(buildLayout())
        render()
        requestNotificationPermission()
    }

    override fun onResume() {
        super.onResume()
        ServerRuntime.refreshNetwork()
        handler.post(ticker)
    }

    override fun onPause() {
        handler.removeCallbacks(ticker)
        super.onPause()
    }

    // --- 视图 ---

    private fun buildLayout(): View {
        val root = ScrollView(this)
        val column = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(18), dp(18), dp(18), dp(24))
        }
        root.addView(column)

        column.addView(label("NYCDesk 服务器（手机端）", 22f, bold = true))
        column.addView(label("信令 + 中继 + 入口分流，全部跑在这台手机上", 13f, color = MUTED))

        stateText = label("", 18f, bold = true)
        column.addView(spacer(8))
        column.addView(stateText)
        componentsText = label("", 13f, color = MUTED)
        column.addView(componentsText)
        uptimeText = label("", 12f, color = MUTED)
        column.addView(uptimeText)
        // 启动前就被拒的那些原因（没有对外地址、二进制不可执行、证书生成失败）不会让控制器
        // 进入 Failed —— 一个进程都还没起。这一行负责把它们摆出来，否则用户只看到「已停止」。
        errorText = label("", 13f, color = ERROR)
        column.addView(errorText)

        val actions = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        startButton = button("启动服务器") { startServer() }
        stopButton = button("停止") { stopServer() }
        actions.addView(startButton, weight())
        actions.addView(space(8))
        actions.addView(stopButton, weight())
        column.addView(spacer(12))
        column.addView(actions)

        batteryButton = button("忽略电池优化（后台保活）") { requestIgnoreBatteryOptimizations() }
        column.addView(spacer(8))
        column.addView(batteryButton)

        column.addView(section("别人该连的地址（点一下复制）"))
        addressList = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        column.addView(addressList)
        addressHint = label("（还没有可用的本机地址：连上 Wi-Fi 或等网络就绪）", 13f, color = MUTED)
        column.addView(addressHint)
        warningText = label("", 13f, color = WARN)
        column.addView(warningText)

        // 这一栏决定了客户端「中继」那一路去拨哪个地址。曾经它留空时自动挑一个本机地址，
        // 于是一条从 5G 拨手机自身 IPv6 的路永远 NoRouteToHost —— 留空现在等于「中继关闭」。
        column.addView(section("对外入口（中继下发给客户端的地址）"))
        column.addView(
            label(
                "填域名或公网 IPv4，可带端口（例：aisvr.asia:8443）。留空 = 中继关闭：" +
                    "客户端只剩直连，切网/蜂窝后就再也连不回来。",
                12f,
                color = MUTED,
            ),
        )
        advertiseField = EditText(this).apply {
            hint = "例：aisvr.asia:8443 或 119.166.153.113:8443"
            inputType = InputType.TYPE_CLASS_TEXT
            setSingleLine(true)
            setText(ServerRuntime.advertisedHostOverride)
            textSize = 13f
        }
        column.addView(advertiseField)
        relayText = label("", 12f)
        column.addView(relayText)
        val relayActions = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        relayActions.addView(button("应用对外入口") {
            ServerRuntime.updateAdvertisedHost(advertiseField.text.toString())
            toast("已保存；下次启动生效")
            render()
        }, weight())
        relayActions.addView(space(8))
        selfCheckButton = button("中继自检") { runSelfCheck() }
        relayActions.addView(selfCheckButton, weight())
        column.addView(relayActions)
        selfCheckText = label("", 12f, color = MUTED)
        selfCheckText.setTextIsSelectable(true)
        column.addView(selfCheckText)

        column.addView(section("版本更新"))
        updateField = EditText(this).apply {
            hint = "更新地址，如 https://你的域名/upgrade"
            inputType = InputType.TYPE_TEXT_VARIATION_URI
            setSingleLine(true)
            textSize = 14f
        }
        column.addView(updateField)
        updateButton = button("检查更新") { runUpdateCheck() }
        column.addView(updateButton)
        updateText = label("", 12f, color = MUTED)
        updateText.setTextIsSelectable(true)
        column.addView(updateText)
        column.addView(
            label(
                "· 安装包会先按发布签名证书与 sha256 校验；校验不过就不装。" +
                    "· 系统会弹出安装界面，需要你点一下「安装」（普通 App 不能静默安装）。",
                12f,
                color = MUTED,
            ),
        )

        column.addView(section("服务器证书指纹（填进客户端的 pin）"))
        pinText = mono("")
        pinText.setTextIsSelectable(true)
        column.addView(pinText)
        noteText = label("", 12f, color = MUTED)
        column.addView(noteText)
        column.addView(button("复制指纹") {
            val pin = ServerRuntime.pin
            if (pin == null) {
                toast("还没有指纹：先点启动")
            } else {
                copy("nycdesk-pin", pin)
                toast("指纹已复制")
            }
        })

        column.addView(section("端口（停止后才能改）"))
        entryField = portField("入口", ServerRuntime.ports.entry)
        signalingField = portField("信令", ServerRuntime.ports.signaling)
        relayField = portField("中继", ServerRuntime.ports.relay)
        stunField = portField("STUN", ServerRuntime.ports.stun)
        for (field in listOf(entryField, signalingField, relayField, stunField)) {
            column.addView(field)
        }
        column.addView(button("应用端口") { applyPorts() })

        column.addView(section("日志（最近 ${ServerRuntime.log.capacity} 行）"))
        logScroll = ScrollView(this).apply {
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                dp(280),
            )
        }
        logText = mono("")
        logText.textSize = 11f
        logScroll.addView(logText)
        column.addView(logScroll)

        val logActions = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        logActions.addView(button("复制日志") {
            copy("nycdesk-log", ServerRuntime.log.asText())
            toast("日志已复制")
        }, weight())
        logActions.addView(space(8))
        logActions.addView(button("清空日志") {
            ServerRuntime.log.clear()
            render()
        }, weight())
        column.addView(logActions)

        column.addView(section("说明"))
        column.addView(
            label(
                "· 服务器的三个组件（muxd 8443 / signaling 9443 / relay 9444）与 STUN 3478 一起启动；" +
                    "没填对外入口时 relay 不启动（入口也不带 -relay），其余照常。\n" +
                    "· 蜂窝网络下运营商给的是 NAT 内网地址（100.64.0.0/10），外网无法主动连入；" +
                    "只有在同一个局域网内、或运营商分配了公网 IPv6 时才能被远程连到。\n" +
                    "· 中继要能用，「对外入口」必须真的转发到这台手机的端口（路由器端口转发 / DDNS）；" +
                    "手机自己算不出公网地址，这一项永远由你填。\n" +
                    "· 证书首次启动时生成并保存在应用私有目录；指纹不变就说明还是同一台服务器，" +
                    "不要删除 App 数据（那会换证书，所有客户端都要重新填指纹）。\n" +
                    "· 指纹是签发 CA 的 SPKI SHA-256（64 位小写 hex），与客户端钉的是同一个值。",
                12f,
                color = MUTED,
            ),
        )
        return root
    }

    private fun portField(name: String, value: Int): EditText =
        EditText(this).apply {
            hint = "$name 端口"
            inputType = InputType.TYPE_CLASS_NUMBER
            setSingleLine(true)
            setText(value.toString())
            textSize = 14f
        }

    // --- 动作 ---

    private fun startServer() {
        ServerRuntime.refreshNetwork()
        when (ServerRuntime.relayDecision()) {
            is RelayAdvertisement.Decision.Disabled ->
                toast("中继关闭：没有填对外入口。客户端切到外网后只能靠直连")
            is RelayAdvertisement.Decision.Advertise -> Unit
        }
        ServerService.startFrom(this)
    }

    /**
     * 中继自检：往自己的入口发一条中继前导，看回什么。
     *
     * 为什么要做成界面按钮而不是只在日志里：现场那次「连不上手机 IPv6」时，日志只说明
     * 中继起来了，没有任何一条能回答「从外面拨这个地址会怎样」。这条把「本机到入口」与
     * 「本机到公网入口」两段分开报，用户点一下就能把结论贴给我。
     */
    private fun runSelfCheck() {
        selfCheckButton.isEnabled = false
        selfCheckText.text = "自检中…（每条最多 3 秒；服务器没启动时本机那条会报超时）"
        Thread {
            val lines = runCatching { ServerRuntime.selfCheck() }
                .getOrElse { listOf("自检本身失败：${it.message}") }
            runOnUiThread {
                selfCheckText.text = lines.joinToString("\n")
                selfCheckButton.isEnabled = true
                render()
            }
        }.start()
    }

    /**
     * 检查更新。整条流程在后台线程跑，结论只用一段文字回给用户：
     * 校验失败要说清是"校验不过"而不是"网络不好"（处置完全不同）。
     */
    private fun runUpdateCheck() {
        val base = updateField.text.toString().trim()
        if (base.isEmpty()) {
            toast("先填更新地址（https://…/upgrade）")
            return
        }
        if (!base.startsWith("https://")) {
            toast("更新地址必须是 https")
            return
        }
        updateButton.isEnabled = false
        updateText.text = "检查中…"
        Thread {
            val outcome = runCatching { UpdateFlow(AndroidUpdateDeps(this, base)).run() }
                .getOrElse {
                    UpdateOutcome.Failed(
                        com.nycdesk.server.core.UpdateReasons.MANIFEST_UNREACHABLE,
                        "检查更新失败：${it.message}",
                    )
                }
            runOnUiThread {
                updateText.text = describeUpdate(outcome)
                updateButton.isEnabled = true
            }
        }.start()
    }

    private fun describeUpdate(outcome: UpdateOutcome): String = when (outcome) {
        is UpdateOutcome.UpToDate -> UpdateTexts.upToDate(outcome.version)
        is UpdateOutcome.Available -> "发现新版本 ${outcome.version}"
        is UpdateOutcome.InstallStarted ->
            UpdateTexts.installPrompt(outcome.version) +
                if (outcome.needsUserAction) "" else "（系统允许静默安装）"
        is UpdateOutcome.Rejected -> outcome.text
        is UpdateOutcome.Failed -> outcome.text
    }

    private fun stopServer() {
        startService(ServerService.stopIntent(this))
    }

    private fun applyPorts() {
        when (val parsed = ServerPorts.parse(
            entryField.text.toString(),
            signalingField.text.toString(),
            relayField.text.toString(),
            stunField.text.toString(),
        )) {
            is ServerPorts.Parsed.Invalid -> toast(parsed.errors.joinToString("\n"))
            is ServerPorts.Parsed.Ok -> {
                val problems = ServerRuntime.updatePorts(parsed.ports)
                if (problems.isEmpty()) {
                    toast("端口已保存：入口 ${parsed.ports.entry}。客户端要改成这个端口")
                } else {
                    toast(problems.joinToString("\n"))
                }
            }
        }
    }

    private fun requestIgnoreBatteryOptimizations() {
        if (!PlatformCompat.supportsBatteryOptimizationExemption(Build.VERSION.SDK_INT)) {
            // 21-22 没有「忽略电池优化」这套机制，只能让用户去系统的「受保护应用」名单里手动加。
            toast("这台 Android 没有「忽略电池优化」设置：请在系统设置里把本应用加入受保护应用/自启动白名单")
            return
        }
        if (Build.VERSION.SDK_INT < PlatformCompat.MIN_SDK_BATTERY_OPTIMIZATION) {
            return
        }
        val power = getSystemService(Context.POWER_SERVICE) as? PowerManager
        if (power?.isIgnoringBatteryOptimizations(packageName) == true) {
            toast("已经不受电池优化限制")
            return
        }
        val intent = Intent(Settings.ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS)
            .setData(Uri.parse("package:$packageName"))
        runCatching { startActivity(intent) }.onFailure {
            // 部分 ROM 移除了这个页面：退回应用详情页，让用户自己关掉「省电策略」。
            toast("这台手机没有该设置页：请在「应用信息 → 电池」里把省电策略设为无限制")
        }
    }

    private fun requestNotificationPermission() {
        if (!PlatformCompat.needsPostNotificationsPermission(Build.VERSION.SDK_INT)) {
            return
        }
        if (Build.VERSION.SDK_INT < PlatformCompat.MIN_SDK_RUNTIME_PERMISSIONS) {
            return
        }
        if (checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), REQUEST_NOTIFICATIONS)
        }
    }

    private fun copy(label: String, text: String) {
        val clipboard = getSystemService(Context.CLIPBOARD_SERVICE) as? ClipboardManager ?: return
        clipboard.setPrimaryClip(ClipData.newPlainText(label, text))
    }

    // --- 渲染 ---

    private fun render() {
        val state = ServerRuntime.state
        stateText.text = state.label()
        stateText.setTextColor(
            when (state) {
                is ServerState.Running -> OK
                is ServerState.Failed -> ERROR
                is ServerState.Starting -> MUTED
                else -> Color.DKGRAY
            },
        )
        componentsText.text = ServerRuntime.componentsSummary()
        val failure = ServerRuntime.lastError
        errorText.text = failure?.let { "最近一次启动失败：$it" }.orEmpty()
        errorText.visibility = if (failure == null) View.GONE else View.VISIBLE
        startButton.isEnabled = state !is ServerState.Running && state !is ServerState.Starting
        stopButton.isEnabled = state !is ServerState.Stopped

        val port = ServerRuntime.ports.entry
        val addresses = ServerRuntime.addresses
        val addressCacheKey = addresses.joinToString(",") + "#" + port
        if (addressCacheKey != addressKey) {
            addressKey = addressCacheKey
            renderAddresses(addresses, port)
        }
        uptimeText.text = if (state is ServerState.Running) {
            "已连续运行 ${ServerRuntime.uptimeMinutes()} 分钟 · 服务重建 ${ServerRuntime.serviceRestarts} 次"
        } else {
            ""
        }
        renderRelay()
        warningText.text = ServerRuntime.reachabilityWarning().orEmpty()
        warningText.visibility = if (warningText.text.isNullOrEmpty()) View.GONE else View.VISIBLE

        val pin = ServerRuntime.pin
        pinText.text = pin ?: "（还没有证书：第一次点「启动」时生成）"
        val notes = buildList {
            ServerRuntime.notes.forEach { add(it) }
            if (ServerRuntime.certificateRegenerated && pin != null) {
                add("这是本次新生成的证书：客户端要重新填这条指纹（服务器换了一张身份）")
            }
        }
        noteText.text = notes.joinToString("\n")
        noteText.visibility = if (notes.isEmpty()) View.GONE else View.VISIBLE

        val atBottom = logScroll.scrollY + logScroll.height >= logText.height - dp(32)
        val text = ServerRuntime.log.tail().joinToString("\n")
        if (logText.text?.toString() != text) {
            logText.text = text
            if (atBottom) {
                logScroll.post { logScroll.fullScroll(View.FOCUS_DOWN) }
            }
        }
    }

    private fun renderRelay() {
        relayText.text = when (val decision = ServerRuntime.relayDecision()) {
            is RelayAdvertisement.Decision.Advertise -> {
                val head = "中继广告地址：${decision.host}:${decision.port}"
                if (decision.warnings.isEmpty()) {
                    head
                } else {
                    head + decision.warnings.joinToString("\n", prefix = "\n") { "· $it" }
                }
            }
            is RelayAdvertisement.Decision.Disabled ->
                "中继广告地址：未配置 —— 中继不启动，入口也不带 -relay.\n" +
                    "客户端可以直连（同局域网/公网 IPv6），但换网就回不来。"
        }
    }

    /**
     * 每个地址一行、可点复制。
     *
     * 为什么值得做成可点：用户两台手机都在同一个 192.168.1.x 网段，走内网地址是个位数毫秒，
     * 比绕公网（含 894ms 的往返）强得多。地址不能复制，用户就只能手抄一串数字，抄错一位
     * 就是「连不上」。
     */
    private fun renderAddresses(addresses: List<String>, port: Int) {
        addressList.removeAllViews()
        addressHint.visibility = if (addresses.isEmpty()) View.VISIBLE else View.GONE
        for (host in addresses) {
            val endpoint = NetworkAddresses.endpoint(host, port)
            val row = TextView(this).apply {
                text = "📋 $endpoint（${NetworkAddresses.classify(host).label}）"
                typeface = Typeface.MONOSPACE
                textSize = 14f
                setPadding(0, dp(7), 0, dp(7))
                setTextColor(
                    if (NetworkAddresses.isAdvertisable(NetworkAddresses.classify(host))) OK else MUTED,
                )
                setOnClickListener {
                    copy("nycdesk-addr", endpoint)
                    toast("已复制 $endpoint")
                }
            }
            addressList.addView(row)
        }
    }

    // --- 小工具 ---

    private fun label(text: String, size: Float, bold: Boolean = false, color: Int = Color.DKGRAY) =
        TextView(this).apply {
            this.text = text
            textSize = size
            if (bold) typeface = Typeface.DEFAULT_BOLD
            setTextColor(color)
        }

    private fun mono(text: String) = TextView(this).apply {
        this.text = text
        typeface = Typeface.MONOSPACE
        textSize = 13f
        setTextColor(Color.DKGRAY)
    }

    private fun section(title: String) = label(title, 15f, bold = true).apply {
        setPadding(0, dp(20), 0, dp(4))
    }

    private fun button(text: String, action: () -> Unit) = Button(this).apply {
        this.text = text
        textSize = 14f
        gravity = Gravity.CENTER
        setOnClickListener { action() }
    }

    private fun weight() = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)

    private fun space(width: Int) = View(this).apply {
        layoutParams = LinearLayout.LayoutParams(dp(width), 1)
    }

    private fun spacer(height: Int) = View(this).apply {
        layoutParams = LinearLayout.LayoutParams(1, dp(height))
    }

    private fun dp(value: Int): Int = (value * resources.displayMetrics.density).toInt()

    private fun toast(text: String) = Toast.makeText(this, text, Toast.LENGTH_LONG).show()

    private companion object {
        const val REFRESH_MS = 700L
        const val REQUEST_NOTIFICATIONS = 19
        val OK = Color.rgb(0x1B, 0x7A, 0x35)
        val WARN = Color.rgb(0xB0, 0x5A, 0x00)
        val ERROR = Color.rgb(0xB3, 0x26, 0x1E)
        val MUTED = Color.rgb(0x60, 0x60, 0x60)
    }
}
