package com.nycdesk.app

import android.app.Activity
import android.graphics.Color
import android.os.Bundle
import android.text.Editable
import android.text.TextWatcher
import android.util.Log
import android.view.Gravity
import android.view.inputmethod.BaseInputConnection
import android.view.inputmethod.InputMethodManager
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.ViewGroup
import android.widget.Button
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.HorizontalScrollView
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import com.nycdesk.app.crypto.DeviceIdentity
import com.nycdesk.app.crypto.IdentityState
import com.nycdesk.app.crypto.KeystoreIdentityProvider
import com.nycdesk.app.input.ModifierState
import com.nycdesk.app.input.NormalizedPoint
import com.nycdesk.app.input.ScanCodes
import com.nycdesk.app.input.SoftKeyboardBridge
import com.nycdesk.app.input.TextDiffPlanner
import com.nycdesk.app.media.DecoderSlot
import com.nycdesk.app.media.VideoDecoder
import com.nycdesk.app.media.VideoFrameAssembler
import com.nycdesk.app.media.VideoSize
import com.nycdesk.app.net.DevTrust
import com.nycdesk.app.net.EndpointConfig
import com.nycdesk.app.net.ManifestTrust
import com.nycdesk.app.net.SessionClient
import com.nycdesk.app.net.SignalingClient
import com.nycdesk.app.net.TlsPin
import com.nycdesk.app.net.TrustKeys
import com.nycdesk.app.net.TrustResolver
import com.nycdesk.app.protocol.Candidate
import com.nycdesk.app.protocol.RemoteDisplay
import com.nycdesk.app.protocol.Reply
import com.nycdesk.app.view.InputPadView
import com.nycdesk.app.view.RemoteViewport
import java.io.File
import java.io.IOException
import java.util.Locale
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors
import kotlin.math.roundToInt

private const val TAG = "NycDeskMain"

/**
 * NYCDesk Android 主控端入口。
 *
 * 真实链路（本阶段新增）：
 *   1) [SignalingClient] 连信令服务器：TCP + TLS 1.3 + devcert SPKI pin 校验；
 *   2) ping/ping_reply 确认协议口径 → lookup(配对码) 拿被控端 candidates；
 *   3) [SessionClient] 连 candidate 的 P2P 通道：`[u32 LE][裸 JSON]` 帧发 session.input
 *      （x_norm/y_norm 0..10000，复用 [InputPadView] + InputMapper），读 echo 验证对端解码；
 *      会话层是裸 JSON（无 {id,body} 信封），与 native codec EncodeInput 逐字段对齐。
 *   4) 可选 SRP-6a：若 intent 带 srp_code（对端 --require-code），在 P2P 建立后、输入前跑
 *      hello→challenge→response→start(M2 验证)；走信令的默认路径不握手（配对码只做 lookup）。
 *
 * 纪律：
 *   - 画面解码本轮做不到真实能力，UI 上显式标注 PARTIAL，不伪造成功；
 *   - "界面预览（模拟）"始终标注为模拟，不建连接、不发包；
 *   - 连接失败如实写入 errorText，不显示假的"已连接"；
 *   - 被控端 tab 仍仅置灰图标（用户指令：被控端暂不开发）。
 */
class MainActivity : Activity() {
    private lateinit var tabController: TextView
    private lateinit var tabControlled: TextView
    private lateinit var controllerPane: View
    private lateinit var controlledPane: View

    // 连接页控件
    private lateinit var hostInput: EditText
    private lateinit var portInput: EditText
    private lateinit var endpointInfo: TextView
    private lateinit var codeInput: EditText
    private lateinit var pinInput: EditText
    private lateinit var connectButton: Button
    private lateinit var previewButton: Button
    private lateinit var errorText: TextView

    // 会话页控件
    private lateinit var connectPane: View
    private lateinit var sessionPane: View
    private lateinit var sessionMeta: TextView
    private lateinit var videoBox: FrameLayout
    private lateinit var videoSurface: SurfaceView
    private lateinit var videoPlaceholder: TextView
    private lateinit var videoStats: TextView
    private lateinit var geometryLabel: TextView
    private lateinit var resetZoomButton: Button
    private lateinit var coordReadout: TextView

    /// 画面几何（宽高比 + 本地缩放）：视频视图与输入采集板共用这一份状态。
    private val viewport = RemoteViewport()

    /// 解码器上报的真实画面尺寸；null 表示还没收到（此时按 16:9 摆放）。
    private var remoteVideoSize: VideoSize? = null

    private var inputPad: InputPadView? = null

    /// 被控端屏表（lookup_reply.device.displays）。空 = 旧 host 未上报 = 单屏：
    /// 界面**不给**选择入口，行为与多屏支持之前逐字节一致。
    private var displays: List<RemoteDisplay> = emptyList()

    /// 当前选中的目标屏（0 = 主屏）。只有在 [displays] 多于一块时才可能非 0。
    private var selectedDisplayId: Int = 0

    /// 屏选择器整行（含标签）；单屏时整行 GONE，不占高度。
    private var displayRow: LinearLayout? = null
    private var displayChipRow: LinearLayout? = null
    private val displayChips: MutableMap<Int, Button> = mutableMapOf()

    /// 左键锁存状态。单击/长按只能表达「按一下左键」「按住右键」，而**移动窗口、拖选文本、
    /// 拖文件**都必须「按住左键再移动」；单指拖动在这套手势里被刻意定义为「只移动光标」。
    /// 所以另给一个显式的「按住左键」开关，而不是改拖动语义（改了会让日常移动光标变成拖拽）。
    private var leftButtonLatched = false

    /// 最近一次上报给远端的归一化坐标。锁存左键时就按这个点按下，避免「按下」与「光标所在处」不一致。
    private var lastPoint = NormalizedPoint(5000, 5000)

    private lateinit var leftLatchButton: Button

    /// 输入采集板当前是否「鼠标模式」（触摸板语义）。
    ///
    /// true  ：单指拖动位移 → 远端光标相对位移（`session.input.dx/dy`）；轻点在光标处点击。精确操作。
    /// false ：单指位置直接映射成远端坐标；轻点在指尖处点击。点大按钮/拖滚动条。
    ///
    /// 默认 true：远程桌面用户九成时间是在找精确落点（点菜单、点小图标），
    /// 默认直接点击反而更容易误点到隔壁控件。
    private var isMouseMode = true

    /// 触摸板增益：手指每走 1 本 View 像素，远端光标走多少远端物理像素。
    ///
    /// 由采集板尺寸与远端画面尺寸实时反算（见 [updatePointerGain]），
    /// 保证「手指从板左扫到右」大约等于「光标走完半个屏」，不随设备分辨率变化。
    private var pointerGain = 1.5f

    private var modeToggle: Button? = null

    /// 粘滞锁存的修饰键（Ctrl/Alt）。软键盘输入与特殊键共用这一份状态，不各算各的，
    /// 否则一边锁着 Ctrl、另一边按掩码 0 发键，远端会把 Ctrl 掐掉。
    private val modifierState = ModifierState()

    /// 修饰键按钮 → 锁存可视化。锁存时高亮，用户才知道现在按着 Ctrl。
    private val modifierButtons = LinkedHashMap<SpecialKey, Button>()

    /// 软键盘输入框：把 EditText 的编辑动作经 SoftKeyboardBridge 转成协议发送。
    private var softKeyboardField: EditText? = null
    private var softKeyboardBridge: SoftKeyboardBridge? = null

    // 真实连接句柄（后台线程创建，UI 线程持有）
    private var signaling: SignalingClient? = null

    /** 本次会话的设备身份说明（指纹前 8 字节 / 未就位 / 未注册），由连接线程写入。 */
    private var identityLabel: String = ""

    /**
     * 会话通道实际走上的传输方式（由 [connectSessionChannel] 写）。
     *
     * 界面读它而不是读 `SessionClient` 的字段：没有 session_pins 时根本不会建 TLS，
     * 那时也要能如实显示"明文"而不是留空让人猜。
     */
    private var sessionTransportLabel: String = ""
    private var session: SessionClient? = null
    private var echoThread: Thread? = null
    // 解码器与 Surface 的绑定交给 DecoderSlot（见 media/DecoderSlot.kt）。
    // 为什么不让 Activity 自己攥着 videoDecoder：SurfaceView 的 surface 会被系统销毁重建
    // （切后台、旋转、分屏），而 MediaCodec 把 surface 记在 configure 那一刻——surface 失效
    // 之后它不报错，只把帧渲染到没人显示的地方，用户看到的是**永久黑屏**。
    private val decoderSlot = DecoderSlot<VideoDecoder> { decoder -> decoder.close() }
    private var videoSurfaceCallbackBound = false
    private var firstFrameRendered = false

    // 触摸回调在 UI 线程触发，socket 写必须切后台线程（否则 NetworkOnMainThreadException）。
    // 单线程保证输入帧顺序与 seq 一致。
    private val inputExecutor: ExecutorService = Executors.newSingleThreadExecutor { r ->
        Thread(r, "nycdesk-input-send").apply { isDaemon = true }
    }

    private var busy = false
    private var connected = false
    private var autoConnect = false

    /// 当前生效的端点（内置默认 / 本地 endpoint.json / 用户填写）。
    private var endpoint: EndpointConfig.Resolved? = null

    /// 本次生效的服务端身份（来自验签通过的 manifest 或显式 devtrust）。null = 没有可信身份。
    private var trust: ManifestTrust.Resolved? = null

    /// 配置层（内置默认或 endpoint.json）给出的地址。用户层只在**与之不同**时才写盘：
    /// 把配置层的值抄进用户层，会让运维后来下发的新地址被这条过期的用户层永久压住。
    private var configLayerAddr: String? = null

    // 可选 SRP 配对码：仅在被控端开启 --require-code 时提供；走信令的默认路径留空（配对码只做 lookup）。
    // 这是 native/client/main.cpp:536-539 的口径——信令路径与直连 SRP 路径互斥。
    private var srpCode: String? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(buildRoot())
        loadEndpoint()
        prefillFromIntent()
        wireEvents()
        renderState()
        // 首帧之前也要按 16:9 摆好画面（否则会先按 MATCH_PARENT 拉伸一帧再跳）。
        refreshGeometry()
        if (autoConnect) attemptConnect(simulated = false)
    }

    /**
     * 解析端点：内置默认 < 本地 `filesDir/endpoint.json` < 用户填写（SharedPreferences）。
     *
     * 三层都没有可用值时必须**明确报错**并把地址清空：静默连一个内置的局域网地址，
     * 会让「其实没配置」表现为「连不上某某机器」，排查方向整个跑偏。
     */
    private fun loadEndpoint() {
        val prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
        val trusted = loadTrust()
        val userText = prefs.getString(KEY_USER_ENDPOINT, null)
        val configFile = File(filesDir, EndpointConfig.CONFIG_FILE_NAME)
        val configText = if (configFile.exists()) runCatching { configFile.readText() }.getOrNull() else null
        try {
            val now = System.currentTimeMillis()
            // 先解一次不带用户层的，拿到「配置层给出的地址」作为用户层是否该存在的判据。
            val base = EndpointConfig.resolve(now, configText, configFile.path, null)
            configLayerAddr = base.endpoint.addr
            val user = EndpointConfig.decodeUserLayer(userText)?.let {
                try {
                    EndpointConfig.validate(it)
                } catch (e: EndpointConfig.ConfigException) {
                    throw EndpointConfig.ConfigException("用户层：${e.message}")
                }
            }
            val resolved = if (user != null) EndpointConfig.resolve(now, configText, configFile.path, user) else base
            endpoint = resolved
            endpointInfo.text = resolved.originLabel
            endpointInfo.setTextColor(Color.parseColor("#8B949E"))
            hostInput.setText(resolved.endpoint.host)
            portInput.setText(resolved.endpoint.port.toString())
            if (resolved.endpoint.pins.isNotEmpty()) pinInput.setText(resolved.endpoint.pins.first())
        } catch (e: Exception) {
            endpoint = null
            configLayerAddr = null
            hostInput.setText("")
            portInput.setText("")
            pinInput.setText("")
            endpointInfo.text = EndpointConfig.NO_ENDPOINT_MESSAGE
            endpointInfo.setTextColor(Color.parseColor("#F85149"))
            showError("${EndpointConfig.NO_ENDPOINT_MESSAGE}（${e.message}）")
        }
    }

    /**
     * 取服务端身份（W1.5）：只认验签通过的 manifest。
     *
     * 失败时**不填任何 pin**：开发里那条"内置 devcert pin"已经不在了，
     * 而"连不上"比"悄悄用开发身份连上"正确得多——后者会让运维以为生产链路已经通。
     */
    private fun loadTrust(): ManifestTrust.Resolved? {
        // 真机上没有 -D：显式 intent（--ez devtrust true）是唯一能打开开发信任的入口。
        // release 源集里这是空实现，生产不受影响。
        DevTrust.requestFromIntent(intent)
        val devTrust = DevTrust.enabled()
        return try {
            val resolved = TrustResolver.resolve(
                filesDir = filesDir,
                nowMs = System.currentTimeMillis(),
                keys = TrustKeys.keySet(),
                devTrust = devTrust,
            )
            if (resolved.source == ManifestTrust.Source.DEV_TRUST) {
                DevTrust.announce("没有可用的签名 manifest（devtrust 开关已显式打开）")
            }
            Log.i(TAG, "trust.resolved " + TrustResolver.describe(resolved))
            trust = resolved
            resolved
        } catch (e: ManifestTrust.TrustException) {
            trust = null
            Log.w(TAG, "trust.unavailable " + e.message)
            showError("${EndpointConfig.NO_TRUST_MESSAGE}（${e.message}）")
            null
        }
    }

    /// 只有用户**真的改了地址**才写用户层；改回配置层的值就删掉用户层（让运维下发的地址重新生效）。
    private fun persistUserLayer(host: String, port: Int) {
        val prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
        val addr = "$host:$port"
        val editor = prefs.edit()
        if (addr == configLayerAddr) {
            editor.remove(KEY_USER_ENDPOINT)
        } else {
            editor.putString(
                KEY_USER_ENDPOINT,
                EndpointConfig.encodeUserLayer(EndpointConfig.Endpoint(host, port)),
            )
        }
        editor.apply()
        val base = endpoint
        if (base != null) {
            val shown = if (addr == configLayerAddr) base.pinSource else EndpointConfig.Source.USER
            val source = if (addr == configLayerAddr) base.source else EndpointConfig.Source.USER
            endpointInfo.text = "端点来源：${source.label} · 身份（pin）来源：${shown.label} · $addr"
            endpointInfo.setTextColor(Color.parseColor("#8B949E"))
        }
    }

    /**
     * 证书/pin 被拒时的附加诊断：地址与身份来自不同层级时明说病根。
     *
     * 只报 `TLS_PIN_MISMATCH` 会让运维去查 pin，而真实原因是「他改了地址没换身份」
     * （pin 是证书公钥的指纹，换服务器必然换 pin）。所以这里把两个来源分别点名。
     */
    private fun mismatchHint(host: String, port: Int): String {
        if (endpoint?.pinFromDifferentSource != true) return ""
        val addr = "$host:$port"
        val addrSource = if (configLayerAddr != null && addr == configLayerAddr) {
            endpoint?.source ?: EndpointConfig.Source.FILE
        } else {
            EndpointConfig.Source.USER
        }
        val pinSource = endpoint?.pinSource ?: return ""
        if (addrSource == pinSource) return ""
        return "（地址与身份来自不同来源：地址「${addrSource.label}」，pin「${pinSource.label}」" +
            " —— 换服务器必须同时换 pin）"
    }

    /** 允许用 intent extras 预填（配对二维码/自动化联调用），默认不自动连接。 */
    private fun prefillFromIntent() {
        val intent = intent ?: return
        intent.getStringExtra("host")?.let { hostInput.setText(it) }
        val port = intent.getIntExtra("port", 0)
        if (port in 1..65535) portInput.setText(port.toString())
        intent.getStringExtra("code")?.let { codeInput.setText(it) }
        intent.getStringExtra("pin")?.let { pinInput.setText(it) }
        autoConnect = intent.getBooleanExtra("auto_connect", false)
        // 可选：直连场景被控端开了 --require-code 时，用 srp_code 做会话层 SRP-6a 握手。
        intent.getStringExtra("srp_code")?.let { srpCode = it }
    }

    // ---------- UI 构建 ----------

    private fun buildRoot(): View {
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Color.parseColor("#0D1117"))
        }
        root.addView(buildHeader())
        root.addView(buildTabs())
        val body = FrameLayout(this).apply {
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f
            )
        }
        controllerPane = buildControllerPane()
        controlledPane = buildControlledPane()
        body.addView(controllerPane)
        body.addView(
            controlledPane,
            FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT,
            ),
        )
        root.addView(body)
        return root
    }

    private fun buildHeader(): View = TextView(this).apply {
        text = "NYCDesk · Android 主控端（真实连接）"
        textSize = 20f
        setTextColor(Color.parseColor("#E6EDF3"))
        setPadding(dp(20), dp(20), dp(20), dp(12))
    }

    private fun buildTabs(): View = LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        setPadding(dp(16), 0, dp(16), dp(12))
        tabController = tabLabel("主控端")
        tabControlled = tabLabel("被控端（未开放）")
        addView(tabController, tabParams())
        addView(tabControlled, tabParams())
    }

    private fun tabParams(): LinearLayout.LayoutParams = LinearLayout.LayoutParams(
        0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f
    ).apply { setMargins(0, 0, dp(8), 0) }

    private fun tabLabel(text: String): TextView = TextView(this).apply {
        this.text = text
        textSize = 14f
        gravity = Gravity.CENTER
        setPadding(dp(8), dp(12), dp(8), dp(12))
        setTextColor(Color.parseColor("#E6EDF3"))
        background = roundedBox(Color.parseColor("#21262D"))
    }

    private fun buildControllerPane(): View {
        val scroll = ScrollView(this)
        val col = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(16), dp(8), dp(16), dp(24))
        }
        scroll.addView(
            col,
            ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT,
            ),
        )

        connectPane = buildConnectCard()
        sessionPane = buildSessionPane()
        col.addView(connectPane, matchWrap())
        col.addView(sessionPane, matchWrap())
        return scroll
    }

    private fun buildConnectCard(): View = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        background = roundedBox(Color.parseColor("#161B22"))
        setPadding(dp(16), dp(16), dp(16), dp(16))
        addView(sectionTitle("连接到被控端"))
        // 当前生效的端点来源（内置默认 / 本地 endpoint.json / 用户填写）。地址与 pin 来源分行说明：
        // 用户只改地址时 pin 仍来自配置层，这两者不同源正是「连不上」最难查的一类。
        endpointInfo = TextView(this@MainActivity).apply {
            text = "正在读取端点配置…"
            textSize = 12f
            setTextColor(Color.parseColor("#8B949E"))
            setPadding(0, 0, 0, dp(8))
        }
        addView(endpointInfo)
        // 提示串不给任何具体地址：默认值来自端点配置，写死一个局域网地址就是上一版的坑
        // （host.ifEmpty { "192.168.110.228" } 会静默连到谁也说不清的机器）。
        hostInput = labeledInput(this, "信令服务器地址", "来自端点配置")
        portInput = labeledInput(this, "信令端口", "来自端点配置")
        codeInput = labeledInput(this, "配对码（6 位）", "123456")
        pinInput = labeledInput(this, "TLS pin（叶子 SPKI SHA-256，64 位 hex）", "来自端点配置")

        errorText = TextView(this@MainActivity).apply {
            textSize = 13f
            setTextColor(Color.parseColor("#F85149"))
            visibility = View.GONE
        }
        addView(errorText)

        val note = TextView(this@MainActivity).apply {
            text = "连接走真实 TLS 1.3 + pin + 配对握手；失败会在此显示原因"
            textSize = 12f
            setTextColor(Color.parseColor("#484F58"))
            setPadding(0, 0, 0, dp(10))
        }
        addView(note)

        val row = LinearLayout(this@MainActivity).apply { orientation = LinearLayout.HORIZONTAL }
        connectButton = Button(this@MainActivity).apply { text = "连接" }
        previewButton = Button(this@MainActivity).apply { text = "界面预览（模拟）" }
        row.addView(connectButton, btnParams())
        row.addView(previewButton, btnParams())
        addView(row)
    }

    private fun buildSessionPane(): View = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        background = roundedBox(Color.parseColor("#161B22"))
        setPadding(dp(16), dp(16), dp(16), dp(16))
        val topMargin = LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
        ).apply { setMargins(0, dp(16), 0, 0) }
        sessionMeta = TextView(this@MainActivity).apply {
            textSize = 13f
            setTextColor(Color.parseColor("#8B949E"))
        }
        addView(sessionMeta, topMargin)

        val videoBox = FrameLayout(this@MainActivity).apply {
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(240)
            ).apply { setMargins(0, dp(12), 0, 0) }
            setBackgroundColor(Color.parseColor("#010409"))
        }
        this@MainActivity.videoBox = videoBox
        // 尺寸一变（转屏/缩放/分辨率变化）就重算画面内容矩形，否则黑边会停在旧比例上。
        videoBox.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ ->
            applyVideoGeometry()
        }
        videoSurface = SurfaceView(this@MainActivity).apply {
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        videoBox.addView(videoSurface)
        videoPlaceholder = TextView(this@MainActivity).apply {
            text = "PARTIAL：等待远端 H.264 画面\n（收到完整帧并解码上屏后自动撤掉此提示）"
            textSize = 14f
            gravity = Gravity.CENTER
            setTextColor(Color.parseColor("#D29922"))
            setBackgroundColor(Color.parseColor("#AA010409")) // 半透明压在 Surface 上
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT
            )
        }
        videoBox.addView(videoPlaceholder)
        videoStats = TextView(this@MainActivity).apply {
            text = ""
            textSize = 12f
            setTextColor(Color.parseColor("#58A6FF"))
            setBackgroundColor(Color.parseColor("#AA010409"))
            setPadding(dp(8), dp(4), dp(8), dp(4))
            gravity = Gravity.END
            visibility = View.GONE
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            ).apply { gravity = Gravity.END }
        }
        // 帧计数画在画面**之外**：它压在 SurfaceView 上时，凡是「内容填满 videoBox 高度」
        // 的画幅（4:3 及更窄），label 都会盖住画面顶部——V-A-02 里绿块前 17 行被压暗成
        // (1,88,6) 正是这个 #AA010409 的控件合成出来的，几何量测会把它误判成裁切。
        addView(videoStats)
        addView(videoBox)

        // 几何读数行：把「真实帧尺寸」和「本地缩放」摆在明面上——这两项是 1.1/1.4 的验收对象，
        // 不能只靠目测。缩放由双指捏合驱动，复位入口放这里（捏回去也能复位，但一条明确的退路更好）。
        val geoRow = LinearLayout(this@MainActivity).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(0, dp(6), 0, 0)
        }
        geometryLabel = TextView(this@MainActivity).apply {
            textSize = 12f
            setTextColor(Color.parseColor("#8B949E"))
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }
        resetZoomButton = Button(this@MainActivity).apply {
            text = "复位缩放"
            visibility = View.GONE
            setOnClickListener {
                viewport.reset()
                refreshGeometry()
            }
        }
        geoRow.addView(geometryLabel)
        geoRow.addView(resetZoomButton, LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT
        ))
        addView(geoRow)

        // 目标屏选择器（多屏）：紧凑一行，屏表 ≤1 时整行隐藏 —— 绝大多数用户是单屏，
        // 不该为了一个用不到的功能多出两行控件。芯片横向滚动，避免窄屏换行把画面挤下去。
        val pickerRow = LinearLayout(this@MainActivity).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            visibility = View.GONE
            setPadding(0, dp(6), 0, 0)
        }
        pickerRow.addView(TextView(this@MainActivity).apply {
            text = "目标屏"
            textSize = 12f
            setTextColor(Color.parseColor("#8B949E"))
            setPadding(0, 0, dp(8), 0)
        })
        val chipScroller = HorizontalScrollView(this@MainActivity).apply {
            isHorizontalScrollBarEnabled = false
        }
        val chipRow = LinearLayout(this@MainActivity).apply {
            orientation = LinearLayout.HORIZONTAL
            // contentDescription 给的是一个**稳定标识**：自动化按它定位，不靠控件高度猜。
            contentDescription = "目标屏选择器"
        }
        chipScroller.addView(chipRow, ViewGroup.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT
        ))
        pickerRow.addView(chipScroller, LinearLayout.LayoutParams(
            0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f
        ))
        displayRow = pickerRow
        displayChipRow = chipRow
        addView(pickerRow)

        val padLabel = TextView(this@MainActivity).apply {
            text = "输入采集板（轻点=左键 · 长按=右键 · 拖动=移动 · 双指滑=滚动 · 双指捏=缩放）"
            textSize = 13f
            setTextColor(Color.parseColor("#8B949E"))
            setPadding(0, dp(12), 0, dp(6))
        }
        addView(padLabel)

        // 操作模式切换：触摸板 vs 直接点击。
        //
        // 为什么必须是两种而不是一种：这两种模式对「手指移动」的解释互斥，混成一个必然
        // 两头都不像 —— 触摸板要「手指走了多少光标就走多少」（相对、位置由远端维护），
        // 直接点击要「点哪就哪」（绝对、位置由本端算）。原先实现取了两者的坏处：
        // 手势按触摸板算位移，却把位移当绝对坐标上报，于是落点永远差一段累积误差。
        isMouseMode = true
        val modeRow = LinearLayout(this@MainActivity).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(0, dp(4), 0, dp(4))
        }
        modeToggle = Button(this@MainActivity).apply {
            textSize = 13f
            isAllCaps = false
            // contentDescription 是稳定可读标识，E2E 断言模式状态时不依赖按钮文案。
            contentDescription = "mode:touchpad"
            setOnClickListener { setMouseMode(!isMouseMode) }
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }
        modeRow.addView(modeToggle)
        addView(modeRow)

        // 左键锁存开关：「按住左键拖动」是移动窗口/拖选文本的唯一途径，手势层表达不了。
        // 放在采集板正上方，按下它 → 在采集板上拖动 → 再按一次松开，与真实鼠标一致。
        val latchRow = LinearLayout(this@MainActivity).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, dp(4), 0, dp(4))
        }
        leftLatchButton = Button(this@MainActivity).apply {
            text = LATCH_IDLE_LABEL
            textSize = 13f
            isAllCaps = false
            setOnClickListener { toggleLeftLatch() }
        }
        latchRow.addView(leftLatchButton, LinearLayout.LayoutParams(
            0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f
        ))
        addView(latchRow)
        val pad = InputPadView(this@MainActivity).apply {
            setBackgroundColor(Color.parseColor("#0D1117"))
            // 无障碍描述：自定义 View 对读屏软件是「空白控件」，加一句人话是必要的；
            // 同时它给了自动化一个稳定标识（E2E 按 content-desc 找采集板，不靠高度猜）。
            contentDescription = "输入采集板"
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(160)
            )
        }
        addView(pad)

        coordReadout = TextView(this@MainActivity).apply {
            text = "坐标：—  ·  状态：未捕获"
            textSize = 13f
            setTextColor(Color.parseColor("#58A6FF"))
            setPadding(0, dp(8), 0, 0)
        }
        addView(coordReadout)

        // 软键盘输入区（K4/I4）：点一下唤起系统软键盘。
        // ASCII 走按键通道（远端能识别快捷键），中文/emoji 走 session.text。
        val keyboardLabel = TextView(this@MainActivity).apply {
            text = "键盘输入（点此唤起软键盘 · 中文走文本通道）"
            textSize = 13f
            setTextColor(Color.parseColor("#8B949E"))
            setPadding(0, dp(12), 0, dp(6))
        }
        addView(keyboardLabel)
        val keyboardField = EditText(this@MainActivity).apply {
            hint = "点这里输入英文或中文…"
            textSize = 14f
            setTextColor(Color.parseColor("#C9D1D9"))
            setHintTextColor(Color.parseColor("#6E7681"))
            setBackgroundColor(Color.parseColor("#161B22"))
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
            )
            // 单行：多行会让「回车」变成换行而不是发 Enter 键。
            inputType = 0x00000001 // TYPE_CLASS_TEXT
            isSingleLine = true
        }
        softKeyboardField = keyboardField
        addView(keyboardField)

        // 特殊键行：软键盘上的「回车」在单行输入框里不产生 '\n'（被 IME 当成 action），
        // 方向键/Delete/Home 等更是打不出来。这些必须用独立按钮发扫描码，
        // 不能指望 EditText 的文本差异表达——它们根本不改变文本。
        val specialRow = LinearLayout(this@MainActivity).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, dp(6), 0, 0)
        }
        for (spec in SPECIAL_KEYS) {
            val btn = Button(this@MainActivity).apply {
                text = spec.label
                textSize = 11f
                setPadding(0, 0, 0, 0)
                isAllCaps = false
                layoutParams = LinearLayout.LayoutParams(0, dp(38), 1f)
                setOnClickListener {
                    if (spec.toggle) toggleModifierKey(spec) else sendSpecialKey(spec)
                }
            }
            if (spec.toggle) modifierButtons[spec] = btn
            specialRow.addView(btn)
        }
        refreshModifierButtons()
        addView(specialRow)

        val disconnect = Button(this@MainActivity).apply { text = "断开连接" }
        addView(disconnect, btnParams().apply {
            setMargins(0, dp(12), 0, 0)
        })
        disconnect.setOnClickListener { leaveSession() }
    }

    /** 被控端：仅置灰图标 + 说明，本轮零开发（用户指令）。 */
    private fun buildControlledPane(): View = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        gravity = Gravity.CENTER
        setBackgroundColor(Color.parseColor("#0D1117"))
        val icon = ImageView(this@MainActivity).apply {
            setImageResource(android.R.drawable.ic_menu_camera)
            alpha = 0.35f
            scaleType = ImageView.ScaleType.CENTER
            layoutParams = LinearLayout.LayoutParams(dp(72), dp(72))
        }
        addView(icon)
        val title = TextView(this@MainActivity).apply {
            text = "被控端界面"
            textSize = 18f
            gravity = Gravity.CENTER
            setTextColor(Color.parseColor("#8B949E"))
            setPadding(0, dp(12), 0, 0)
        }
        addView(title)
        val note = TextView(this@MainActivity).apply {
            text = "暂未开发（本轮仅保留入口图标）"
            textSize = 13f
            gravity = Gravity.CENTER
            setTextColor(Color.parseColor("#484F58"))
            setPadding(dp(24), dp(8), dp(24), 0)
        }
        addView(note)
    }

    private fun labeledInput(parent: LinearLayout, label: String, hint: String): EditText {
        parent.addView(TextView(this).apply {
            text = label
            textSize = 13f
            setTextColor(Color.parseColor("#8B949E"))
        })
        return EditText(this).apply {
            this.hint = hint
            setTextColor(Color.parseColor("#E6EDF3"))
            setHintTextColor(Color.parseColor("#484F58"))
            isSingleLine = true
            background = roundedBox(Color.parseColor("#0D1117"))
            setPadding(dp(12), dp(10), dp(12), dp(10))
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply { setMargins(0, dp(4), 0, dp(12)) }
            parent.addView(this)
        }
    }

    private fun btnParams(): LinearLayout.LayoutParams = LinearLayout.LayoutParams(
        0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f
    )

    private fun matchWrap(): LinearLayout.LayoutParams = LinearLayout.LayoutParams(
        ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
    )

    private fun sectionTitle(text: String): TextView = TextView(this).apply {
        this.text = text
        textSize = 17f
        setTextColor(Color.parseColor("#E6EDF3"))
        setPadding(0, 0, 0, dp(12))
    }

    private fun roundedBox(color: Int): android.graphics.drawable.Drawable =
        android.graphics.drawable.GradientDrawable().apply {
            setColor(color)
            cornerRadius = dp(8).toFloat()
            setStroke(dp(1), Color.parseColor("#30363D"))
        }

    private fun dp(value: Int): Int =
        (value * resources.displayMetrics.density).toInt()

    /**
     * 左键锁存开关：按下 → 在采集板上拖动 → 再按一次松开。
     *
     * 为什么不是手势：单击已经占用了「按下并立刻抬起」，长按被右键占用，单指拖动被
     * 「只移动光标」占用（那是高频操作，改成拖拽会让日常移动误拖文件/窗口）。
     * 显式开关是唯一不破坏既有语义的表达方式。
     */
    private fun toggleLeftLatch() {
        val press = !leftButtonLatched
        val s = session
        if (s == null) {
            coordReadout.text = "左键锁存：未连接（未发包）"
            return
        }
        inputExecutor.execute {
            try {
                s.sendButton(lastPoint, "Left", press)
                runOnUiThread {
                    leftButtonLatched = press
                    refreshLatchLabel()
                    coordReadout.text =
                        if (press) "左键已按住（在采集板上拖动即可拖窗口/拖选）" else "左键已松开"
                }
            } catch (e: Exception) {
                runOnUiThread { coordReadout.text = "左键锁存失败：${e.message}" }
            }
        }
    }

    private fun resetLeftLatch() {
        if (!leftButtonLatched) return
        leftButtonLatched = false
        refreshLatchLabel()
    }

    // ---------- 目标屏（多屏） ----------

    /**
     * 用 lookup_reply 带回的屏表重建选择器。
     *
     * 屏表为空（旧版被控端）或只有一块屏时**整行隐藏**并复位到主屏：这是绝大多数用户的
     * 场景，多给一个「只能选唯一一项」的下拉只会增加负担。此时下方所有输入都带
     * display_id=0，与被控端按主屏注入的既有行为完全一致。
     */
    private fun applyDisplays(list: List<RemoteDisplay>) {
        displays = list
        if (selectedDisplayId != 0 && list.none { it.id == selectedDisplayId }) {
            // 上次选中的屏不在了（拔了副屏/换了主机）：如实回到主屏，而不是继续发一个
            // 已不存在的 id（那会让被控端每条输入都回退主屏并刷日志）。
            selectedDisplayId = 0
        }
        refreshDisplayPicker()
    }

    /** 重建芯片；屏表 ≤1 时整行收起。 */
    private fun refreshDisplayPicker() {
        val row = displayRow ?: return
        val chipRow = displayChipRow ?: return
        chipRow.removeAllViews()
        displayChips.clear()
        if (displays.size <= 1) {
            row.visibility = View.GONE
            return
        }
        row.visibility = View.VISIBLE
        for (display in displays) {
            // 0 是「主屏」别名：芯片上的真实 id 与主屏等价时，选中值统一记 0，
            // 这样「没选过」与「选了主屏」是同一种状态，不会出现两个都亮的情况。
            val value = if (display.isPrimary) 0 else display.id
            val chip = Button(this@MainActivity).apply {
                text = display.compactLabel()
                textSize = 12f
                isAllCaps = false
                minHeight = 0
                minimumHeight = 0
                setPadding(dp(10), dp(2), dp(10), dp(2))
                alpha = if (value == selectedDisplayId) 1.0f else 0.55f
                setOnClickListener { selectDisplay(value) }
            }
            displayChips[value] = chip
            chipRow.addView(chip, LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply { setMargins(0, 0, dp(6), 0) })
        }
    }

    /**
     * 切换目标屏：改本端的输入 display_id，并让被控端把采集目标换过去。
     *
     * 两件事必须一起做。只改 display_id 会把点击投到一块**画面里看不见**的屏上；
     * 只换采集又会让坐标落在旧屏（用户看到的与点到的不是同一块）。
     */
    private fun selectDisplay(id: Int) {
        if (id == selectedDisplayId) return
        selectedDisplayId = id
        for ((chipId, chip) in displayChips) {
            chip.alpha = if (chipId == id) 1.0f else 0.55f
        }
        val label = displays.firstOrNull { (if (it.isPrimary) 0 else it.id) == id }?.compactLabel()
            ?: "主屏"
        // 会话没起来时只记下选择（连上之后 enterRealSession 会把它下发）。
        session?.requestDisplay(id)
        coordReadout.text = "坐标：—  ·  目标屏切换为 $label  ·  已发送 ${session?.sentCount ?: 0} / 回显 ${session?.echoCount ?: 0}"
    }

    private fun refreshLatchLabel() {
        if (!::leftLatchButton.isInitialized) return
        leftLatchButton.text = if (leftButtonLatched) LATCH_HELD_LABEL else LATCH_IDLE_LABEL
    }

    /**
     * 切换「鼠标模式 / 直接点击模式」。
     *
     * 这个开关改动的是**输入语义**，不只是 UI：鼠标模式下采集板交出相对位移（dx/dy），
     * 远端光标位置由远端维护；直接点击模式下交出指尖位置的绝对映射。
     * 因此切换时要清掉一切"上一模式的残留状态"（左键锁存、长按定时器、本地落点），
     * 否则会出现「鼠标模式里按下左键 → 切到直接点击 → 远端左键永远粘住」。
     */
    private fun setMouseMode(enabled: Boolean) {
        if (isMouseMode == enabled) return
        isMouseMode = enabled
        // 模式切换时远端按键状态必须归位：两个模式对"按下"的落点口径不同。
        resetLeftLatch()
        inputPad?.let { pad ->
            pad.mode = if (enabled) InputPadView.Mode.Touchpad else InputPadView.Mode.Direct
            pad.cancelGesture()
            pad.invalidate()
        }
        updatePointerGain()
        refreshModeLabel()
    }

    private fun refreshModeLabel() {
        val button = modeToggle ?: return
        button.text = if (isMouseMode) MODE_TOUCHPAD_LABEL else MODE_DIRECT_LABEL
        button.contentDescription = if (isMouseMode) "mode:touchpad" else "mode:direct"
        // 非默认的那一档给个描边提示，让人一眼看出"当前不是常规档"，点一下才知道能切。
        button.alpha = if (isMouseMode) 1.0f else 0.75f
    }

    /**
     * 按采集板尺寸与远端画面尺寸反算触摸板增益。
     *
     * 口径：手指从采集板左边缘扫到右边缘，远端光标走完远端画面宽度的一半。
     * 为什么是**一半**而不是整幅：1:1（全幅）时想点屏幕右边缘就得把手指拖到板子最右边、
     * 还得精确停住，手一抖就滑出去；半幅留出两倍余量，靠视线定位而不是靠手指顶到边。
     *
     * 无远端尺寸时退回 [DEFAULT_POINTER_GAIN]：拍脑袋的 1.5 在 1080p 手机上差不多是一半，
     * 至少不会突然变得要么太飘要么推不动。
     */
    private fun updatePointerGain() {
        val pad = inputPad ?: return
        val remote = remoteVideoSize
        val padWidth = pad.width
        if (remote == null || padWidth <= 0) {
            pad.pointerGain = DEFAULT_POINTER_GAIN
            return
        }
        // 远端画面在采集板上按 contain 摆放；手指位移 1px 对应远端 1/scale 个物理像素，
        // 再乘 0.5 的「半幅」意图，就是下面这个表达式。
        val fit = viewport.fit(padWidth.toDouble(), pad.height.toDouble())
        val scale = if (fit.isEmpty) 1.0 else fit.contentWidth / padWidth
        pad.pointerGain = ((1.0 / scale) * TOUCHPAD_HALF_SCREEN).toFloat()
            .coerceIn(MIN_POINTER_GAIN, MAX_POINTER_GAIN)
    }

    // ---------- 交互 ----------

    private fun wireEvents() {
        tabController.setOnClickListener { showPane(controller = true) }
        tabControlled.setOnClickListener { showPane(controller = false) }

        listOf(hostInput, portInput, codeInput, pinInput).forEach { field ->
            field.addTextChangedListener(object : TextWatcher {
                override fun beforeTextChanged(s: CharSequence?, a: Int, b: Int, c: Int) {}
                override fun onTextChanged(s: CharSequence?, a: Int, b: Int, c: Int) {}
                override fun afterTextChanged(s: Editable?) {
                    errorText.visibility = View.GONE
                }
            })
        }

        connectButton.setOnClickListener { attemptConnect(simulated = false) }
        previewButton.setOnClickListener { attemptConnect(simulated = true) }

        wireSoftKeyboard()

        // InputPadView 坐标已经过 LetterboxFit.normalize（相对画面内容矩形，0..10000），
        // 直接构造协议输入帧。
        findInputPad(sessionPane)?.let { pad ->
            // 画面几何与视频视图共用：采集板据此把「画面内容矩形」摆在自己身上，
            // 归一化也相对它算（黑边内夹到边缘），两端看到的与点到的才是同一块区域。
            pad.viewport = viewport
            inputPad = pad
            pad.mode = if (isMouseMode) InputPadView.Mode.Touchpad else InputPadView.Mode.Direct
            pad.onZoom = { focusX, focusY, factor ->
                val changed = viewport.applyPinch(
                    pad.width.toDouble(), pad.height.toDouble(),
                    focusX.toDouble(), focusY.toDouble(), factor.toDouble(),
                )
                if (changed) refreshGeometry()
            }
            // 单指**相对位移**：dx/dy 是手指在本 View 内走过的像素增量（不是落点坐标）。
            //
            // 这里曾经把 (x, y) 当落点坐标发给远端做绝对定位，于是「手指移 10px → 远端光标
            // 跳到画面 10% 处」，且基准随落点变化、抬手就丢，表现为不跟手、点不准、不记忆位置。
            // 位移与位置是两件事，接手方必须先问清楚自己拿到的是哪一个：
            //   ① 放大态 —— 拖画面（纯本端，一个字不发）；
            //   ② 触摸板态 —— 乘增益换成远端物理像素，发 dx/dy 相对位移；
            //   ③ 直接点击态 —— 这里不做，由 [InputPadView.onPoint] 给落点。
            pad.onMove = { dx, dy ->
                when {
                    // ① 优先于模式判断：用户放大是为了看细节，此时拖动的意图一定是挪视口。
                    viewport.isZoomed -> {
                        val moved = viewport.applyPan(
                            pad.width.toDouble(), pad.height.toDouble(),
                            dx.toDouble(), dy.toDouble(),
                        )
                        if (moved) refreshGeometry()
                    }
                    // ② 触摸板：手指走 dx 个本 View 像素 → 远端光标走 dx*gain 个物理像素。
                    //    增益在 updatePointerGain() 里按两端宽度比反算，保证手感与分辨率无关。
                    isMouseMode -> {
                        val gdx = (dx * pointerGain).roundToInt()
                        val gdy = (dy * pointerGain).roundToInt()
                        // 取整到 0 的抖动直接丢：亚像素移动在远端不可见，只会白占带宽与 seq。
                        if (gdx != 0 || gdy != 0) {
                            val s = session
                            if (s != null) {
                                inputExecutor.execute {
                                    try {
                                        s.sendRelative(gdx, gdy)
                                    } catch (e: Exception) {
                                        runOnUiThread { coordReadout.text = "相对移动发送失败：${e.message}" }
                                    }
                                }
                            }
                        }
                    }
                    // ③ 直接点击：落点由 onPoint 报，这里无事可做。
                    else -> Unit
                }
            }
            // 单指**落点**：x/y 已相对画面内容矩形归一化到 0..10000（直接点击模式用）。
            pad.onPoint = { x, y ->
                lastPoint = NormalizedPoint(x, y)
                val s = session
                if (s == null) {
                    coordReadout.text = "坐标：($x, $y)  ·  模拟预览（未发包）"
                } else {
                    inputExecutor.execute {
                        try {
                            s.sendPoint(NormalizedPoint(x, y))
                            val sent = s.sentCount
                            val echo = s.echoCount
                            runOnUiThread {
                                coordReadout.text = "坐标：($x, $y)  ·  已发送 $sent / 回显 $echo"
                            }
                        } catch (e: Exception) {
                            runOnUiThread {
                                coordReadout.text = "坐标：($x, $y)  ·  发送失败：${e.message}"
                            }
                        }
                    }
                }
            }
            pad.onRelease = {
                // 语义已收窄：只有「手势被取消且当时确实按着键」才会走到这里（View 侧保证）。
                // 普通抬手不再发 ReleaseAll，否则每点一下就撤销远端全部按键状态。
                // 锁存状态必须跟着清：ReleaseAll 已经在远端抬起了左键，本地再显示「按住」就是假状态。
                resetLeftLatch()
                val s = session
                if (s == null) {
                    coordReadout.text = "坐标：—  ·  状态：手势取消（模拟预览）"
                } else {
                    inputExecutor.execute {
                        try {
                            s.sendRelease()
                            val sent = s.sentCount
                            val echo = s.echoCount
                            runOnUiThread {
                                coordReadout.text = "坐标：—  ·  ReleaseAll（手势取消兜底）·  已发送 $sent / 回显 $echo"
                            }
                        } catch (e: Exception) {
                            runOnUiThread {
                                coordReadout.text = "坐标：—  ·  ReleaseAll 发送失败：${e.message}"
                            }
                        }
                    }
                }
            }
            // 鼠标按键：tap→左键，长按→右键。Button 名称来自 InputPadView（协议 MouseButton 口径）。
            pad.onButton = { button, x, y, down ->
                lastPoint = NormalizedPoint(x, y)
                val s = session
                val action = if (down) "按下" else "抬起"
                if (s == null) {
                    coordReadout.text = "坐标：($x, $y)  ·  ${button}键$action（模拟预览，未发包）"
                } else {
                    inputExecutor.execute {
                        try {
                            s.sendButton(NormalizedPoint(x, y), button, down)
                            val sent = s.sentCount
                            val echo = s.echoCount
                            runOnUiThread {
                                coordReadout.text =
                                    "坐标：($x, $y)  ·  ${button}键$action  ·  已发送 $sent / 回显 $echo"
                            }
                        } catch (e: Exception) {
                            runOnUiThread {
                                coordReadout.text = "坐标：($x, $y)  ·  ${button}键$action 发送失败：${e.message}"
                            }
                        }
                    }
                }
            }
            // 触摸板模式的按键：发送帧的坐标是「当前光标位置的复述」，host 侧不以它定位
            // （见 SessionClient.sendButtonPreservingCursor 与 input_pipeline.cpp）。
            // 为什么必须和 pad.onButton 分开：pad.onButton 的坐标来自指尖，直接点击模式下
            // 那正是落点；触摸板模式下指尖与远端光标毫无关系，塞进去就成了「点一下先把
            // 光标拽走再按」—— 用户报的「点击时会偏移，无法真正使用」就是这条。
            // 两者语义相反，只能靠 [InputPadView.Mode] 二选一，绝不能共用一个回调。
            pad.onButtonAtCursor = { button, down ->
                val s = session
                val action = if (down) "按下" else "抬起"
                if (s == null) {
                    coordReadout.text = "${button}键$action（触摸板，模拟预览，未发包）"
                } else {
                    inputExecutor.execute {
                        try {
                            s.sendButtonPreservingCursor(button, down)
                            val sent = s.sentCount
                            val echo = s.echoCount
                            runOnUiThread {
                                coordReadout.text = "${button}键$action（触摸板·不动光标）·  已发送 $sent / 回显 $echo"
                            }
                        } catch (e: Exception) {
                            runOnUiThread {
                                coordReadout.text = "${button}键$action 发送失败：${e.message}"
                            }
                        }
                    }
                }
            }
            // 双指滑动 → 滚轮（delta 已由手势层换算成 120 的倍数，正 = 向上滚）。
            pad.onWheel = { delta, x, y ->
                val s = session
                val direction = if (delta > 0) "上滚" else "下滚"
                if (s == null) {
                    coordReadout.text = "坐标：($x, $y)  ·  滚轮 $delta（$direction，模拟预览）"
                } else {
                    inputExecutor.execute {
                        try {
                            s.sendWheel(delta, NormalizedPoint(x, y))
                            val sent = s.sentCount
                            val echo = s.echoCount
                            runOnUiThread {
                                coordReadout.text =
                                    "坐标：($x, $y)  ·  滚轮 $delta（$direction）·  已发送 $sent / 回显 $echo"
                            }
                        } catch (e: Exception) {
                            runOnUiThread {
                                coordReadout.text = "坐标：($x, $y)  ·  滚轮发送失败：${e.message}"
                            }
                        }
                    }
                }
            }
        }
        // 双指手势无法从 adb 表达（见 DebugGestureProbe 的说明），调试变体才注册这条注入通道；
        // release 构建里 attach 立即返回，不存在可被外部触发的输入路径。
        DebugGestureProbe.attach(this, { inputPad }, { softKeyboardField })
    }

    /**
     * 软键盘连不上、但实际常用的一组「非文本键」。
     *
     * 为什么必须单独做按钮：EditText 的文本差异只能表达**字符**。回车在单行输入框里
     * 被 IME 当成 action 吞掉（不产生 '\n'）、方向键/Delete/Home/Tab 根本不改变文本、
     * Ctrl 组合更是无从表达。这些键只能直接发扫描码。
     *
     * Esc / Tab / 方向键 / Delete 在 Set-1 里是 E0 前缀键，扫描码必须带 [ScanCodes.EXTENDED]。
     *
     * Ctrl / Alt 是**粘滞开关**（[toggle]），语义与桌面端 `input_pad_state.dart` 一致：
     * 按一下锁存、再按一下释放。锁存只记状态，不真的按住键——Android 主控随时可能断线，
     * 按住的修饰键会留在远端卡死；击键时由 [TextDiffPlanner.strokeActions] 现场展开。
     */
    private data class SpecialKey(val label: String, val scanCode: Int, val toggle: Boolean = false)

    private companion object {
        /// 用户层端点（用户填写的 host/port）落在自己的 SharedPreferences 里，删掉即「恢复配置默认」。
        const val PREFS_NAME = "nycdesk"
        const val KEY_USER_ENDPOINT = "endpoint_user"
        const val LATCH_IDLE_LABEL = "按住左键（拖动窗口/拖选前按一下）"
        const val LATCH_HELD_LABEL = "左键按住中 · 点此松开"

        /// 触摸板模式按钮文案：明示"手指位移 = 光标位移"，而不是点哪到哪。
        const val MODE_TOUCHPAD_LABEL = "鼠标模式：拖动输入板移动光标（点此切直接点击）"

        /// 直接点击模式按钮文案。
        const val MODE_DIRECT_LABEL = "直接点击模式：点画面哪就点远端哪（点此切鼠标）"

        /// 触摸板增益兜底值：无远端尺寸时用它，2.0 = 手指走 1px 光标走 2px。
        const val DEFAULT_POINTER_GAIN = 2.0f

        /// 触摸板意图：手指扫过整块采集板 ≈ 光标扫过远端画面的这一比例。
        const val TOUCHPAD_HALF_SCREEN = 0.5

        /// 增益下限：再低就"推不动"，手要拖出板子才到屏幕边。
        const val MIN_POINTER_GAIN = 0.25f

        /// 增益上限：再高就"太飘"，1px 手抖光标跳十几个像素，点不中。
        const val MAX_POINTER_GAIN = 8.0f

        val SPECIAL_KEYS = listOf(
            SpecialKey("Ctrl", ScanCodes.LEFT_CTRL, toggle = true),
            SpecialKey("Alt", ScanCodes.LEFT_ALT, toggle = true),
            SpecialKey("Esc", ScanCodes.ESCAPE),
            SpecialKey("Tab", ScanCodes.TAB),
            SpecialKey("↵", ScanCodes.ENTER),
            SpecialKey("←", ScanCodes.ARROW_LEFT),
            SpecialKey("↑", ScanCodes.ARROW_UP),
            SpecialKey("↓", ScanCodes.ARROW_DOWN),
            SpecialKey("→", ScanCodes.ARROW_RIGHT),
            SpecialKey("Del", ScanCodes.DELETE),
        )
    }

    /**
     * 发送一次完整击键（锁存修饰键 down → 键 down/up → 修饰键逆序 up）。
     *
     * 为什么同一个 executor 排队：与软键盘文本共用单线程，保证「先打字后按回车」
     * 的顺序。若回车走别的线程，可能抢在最后一个字符前面到达远端。
     *
     * 动作序列在 UI 线程算好再入队：用户点按钮那一刻看到的锁存状态，就是他期望发出的
     * 状态。放进 executor 里算，可能已经被后来的点击改掉了。
     */
    private fun sendSpecialKey(spec: SpecialKey) {
        val s = session
        if (s == null) {
            coordReadout.text = "键盘：${spec.label}（未连接，未发包）"
            return
        }
        val keys = TextDiffPlanner.strokeActions(spec.scanCode, modifierState.lockedScanCodes)
        inputExecutor.execute {
            try {
                for (key in keys) {
                    s.sendKey(key.scanCode, down = key.down, modifiers = key.modifiers)
                }
            } catch (e: Exception) {
                runOnUiThread { coordReadout.text = "按键 ${spec.label} 发送失败：${e.message}" }
            }
        }
    }

    /**
     * 粘滞修饰键开关：按一下锁存、再按一下释放。
     *
     * 锁存状态只影响后续击键，本身不发包——所以断线时点它也不会有「未发包」的假失败，
     * 锁存与否是纯本地状态，重连后立刻生效。
     */
    private fun toggleModifierKey(spec: SpecialKey) {
        val locked = modifierState.toggle(spec.scanCode)
        refreshModifierButtons()
        coordReadout.text = if (locked) {
            "键盘：${spec.label} 已锁存（接下来每次击键都带 ${spec.label}，软键盘字符也会变成快捷键）"
        } else {
            "键盘：${spec.label} 已释放"
        }
    }

    /** 锁存可视化：锁存 → 高亮底色，未锁存 → 常态底色。 */
    private fun refreshModifierButtons() {
        for ((spec, button) in modifierButtons) {
            val locked = modifierState.isLocked(spec.scanCode)
            button.background = roundedBox(Color.parseColor(if (locked) "#2F81F7" else "#21262D"))
        }
    }

    /** 断开/重连时清掉锁存：跨会话残留会让下一个被控端莫名其妙收到带 Ctrl 的按键。 */
    private fun resetModifierLatch() {
        modifierState.releaseAll()
        refreshModifierButtons()
    }

    /**
     * 软键盘接线（K4 + I4）。
     * 数据流：EditText 内容变化 → [SoftKeyboardBridge] → [TextDiffPlanner] 算差异 →
     * ASCII 走 `session.input`（按键扫描码），中文/emoji 走 `session.text`（文本通道）。
     *
     * 为什么统一挂在 [inputExecutor] 单线程上：两条通道各有独立 seq，但都必须按用户
     * 输入顺序发出。若散到多线程，「先按 a 再删」可能变成「先删再按 a」。
     *
     * 会话未建立时不发包，只更新提示——与触摸板口径一致，不伪造成功。
     */
    private fun wireSoftKeyboard() {
        val field = softKeyboardField ?: return
        val bridge = SoftKeyboardBridge(
            sendKey = { scanCode, down, modifiers ->
                val s = session
                if (s == null) {
                    coordReadout.text = "键盘：扫描码 0x${scanCode.toString(16)} ${if (down) "down" else "up"}（未连接，未发包）"
                } else {
                    inputExecutor.execute {
                        try {
                            s.sendKey(scanCode, down, modifiers)
                        } catch (e: Exception) {
                            runOnUiThread { coordReadout.text = "键盘发送失败：${e.message}" }
                        }
                    }
                }
            },
            sendText = { text, replaceLen ->
                val s = session
                if (s == null) {
                    coordReadout.text = "键盘：文本「${text.take(12)}」（未连接，未发包）"
                } else {
                    inputExecutor.execute {
                        try {
                            s.sendText(text, replaceLen)
                        } catch (e: Exception) {
                            runOnUiThread { coordReadout.text = "文本发送失败：${e.message}" }
                        }
                    }
                }
            },
            // 组合中不放行：拼音串上屏前不发给远端（见 SoftKeyboardBridge 注释）。
            isComposing = { editable ->
                // API 24 起 Editable 本身带组合区间语义，但只有 InputConnection 侧的
                // Spannable 才可靠；这里用 BaseInputConnection 的通用判据：
                // 有未提交的组合 span 即视为组合中。
                editable != null && hasComposingSpan(editable)
            },
            // 锁存状态每次取实时值：构造时快照会让「点了 Ctrl 之后打的字」仍然不带 Ctrl。
            lockedModifiers = { modifierState.lockedScanCodes },
        )
        field.addTextChangedListener(bridge)
        softKeyboardBridge = bridge
    }

    /**
     * 判定 Editable 是否处于 IME 组合态（拼音串尚未选词上屏）。
     *
     * 用 `BaseInputConnection` 的组合区间而不是「字符串是否变化」：用户打英文时组合串
     * 恰好等于最终文字，字符串层面完全分不出来；而组合区间由框架维护，选词提交后
     * 自动收回 -1，语义精确。
     */
    private fun hasComposingSpan(editable: Editable): Boolean {
        val start = BaseInputConnection.getComposingSpanStart(editable)
        val end = BaseInputConnection.getComposingSpanEnd(editable)
        return start >= 0 && end >= 0 && start != end
    }

    private fun findInputPad(root: View): InputPadView? {
        if (root is InputPadView) return root
        if (root is ViewGroup) {
            for (i in 0 until root.childCount) {
                findInputPad(root.getChildAt(i))?.let { return it }
            }
        }
        return null
    }

    private fun attemptConnect(simulated: Boolean) {
        if (busy || connected) return
        val host = hostInput.text.toString().trim()
        val port = portInput.text.toString().trim().toIntOrNull()
        val code = codeInput.text.toString().trim()

        if (simulated) {
            // 模拟预览也要有地址可显示：没有配置就明确报错，绝不静默用一个内置局域网地址顶替。
            if (host.isEmpty() || port == null) {
                showError(EndpointConfig.NO_ENDPOINT_MESSAGE)
                return
            }
            enterSimulatedSession(host, port)
            return
        }

        val problem = when {
            host.isEmpty() -> "请输入信令服务器地址"
            port == null || port !in 1..65535 -> "端口必须为 1..65535"
            code.length != 6 || !code.all { it.isDigit() } -> "配对码必须为 6 位数字"
            else -> null
        }
        if (problem != null) {
            showError(problem)
            return
        }
        val pins = try {
            resolvePins()
        } catch (e: IllegalArgumentException) {
            showError(e.message ?: "TLS pin 格式错误")
            return
        }
        if (pins.isEmpty()) {
            showError(EndpointConfig.NO_TRUST_MESSAGE)
            return
        }
        persistUserLayer(host, port!!)
        startRealConnect(host, port, code, pins)
    }

    /**
     * 本次握手要用的 pin 集合。
     *
     * 默认用 manifest 给的全部（轮换期可能有 2 条）；只有当用户**手改**了输入框，
     * 才以那条为准——否则"运维下发了新 pin"会被一个过期的输入框永久压住（docs §4.2）。
     */
    private fun resolvePins(): List<String> {
        val trusted = trust?.pins.orEmpty()
        val typed = pinInput.text.toString().trim()
        if (typed.isEmpty()) return trusted
        val normalized = TlsPin.normalizePin(typed)
        if (trusted.isEmpty() || trusted.first().equals(normalized, ignoreCase = true)) return trusted
        return listOf(normalized)
    }

    /** 后台线程跑真实握手；任何失败都回到 UI 线程如实报错。 */
    private fun startRealConnect(host: String, port: Int, code: String, pins: List<String>) {
        busy = true
        errorText.visibility = View.GONE
        renderState()

        Thread {
            var sig: SignalingClient? = null
            var sess: SessionClient? = null
            try {
                sig = SignalingClient(host, port, pins)
                sig.connect()                       // TCP + TLS 1.3 + CA 链校验 + pin 固定
                val ping = sig.ping()               // 协议握手往返（nonce 回显）
                val lookup = sig.lookup(code)       // 配对码查被控端（一次性）
                val candidate = lookup.candidates.firstOrNull {
                    it.addr.isNotBlank() && it.port in 1..65535
                } ?: throw IOException("lookup_reply 未返回可用候选（被控端未注册或配对码已用）")

                // 设备身份（P2.1）。顺序不能反：服务端的 TOFU 要求 connect 携带的公钥与
                // **这条连接上**注册过的值逐字节相同（registry/peer.go），所以必须先 register 自己。
                // 身份不可用时**绝不**发占位公钥——那把字符串会让服务端以为比对过了（设计稿 §5）。
                identityLabel = ""
                var pubKey: ByteArray? = null
                when (val identity = KeystoreIdentityProvider().loadOrCreate()) {
                    is IdentityState.Ready -> {
                        pubKey = identity.identity.publicKeySpki
                        Log.i(TAG, "device.identity ready fingerprint=" +
                            identity.identity.shortFingerprint +
                            " tee=" + identity.identity.hardwareBacked)
                        identityLabel = " · 身份 " + identity.identity.shortFingerprint + "…"
                    }
                    is IdentityState.Absent -> {
                        // 降级成"没有身份"，日志与界面都要说清，否则事后无从判断这次没绑定。
                        Log.w(TAG, "device.identity unavailable: " + identity.reason)
                        identityLabel = " · 设备身份未就位"
                    }
                }
                val sessionId = "android-" + System.currentTimeMillis()
                val spki = pubKey
                if (spki != null) {
                    try {
                        val registered: Reply.Register = sig.register(
                            DeviceIdentity.deviceIdFor(
                                DeviceIdentity.FINGERPRINT_PREFIX,
                                DeviceIdentity.fingerprintOf(spki),
                            ),
                            spki,
                        )
                        Log.i(TAG, "device.identity registered device_id=" + registered.deviceId)
                    } catch (e: IOException) {
                        // 注册失败不能让整条会话失败（老路径本来就不带 pub_key），
                        // 但必须留痕并放弃在 connect 上带它，否则必然 AUTH_FAILED。
                        Log.w(TAG, "device.identity register failed: " + e.message)
                        pubKey = null
                        identityLabel += "·未注册"
                    }
                }
                sig.connectSession(sessionId, lookup.deviceId, pubKey)

                // P2P 会话通道：身份来自配置里的 session_pins（被控端证书），不是信令那份 pins。
                sess = connectSessionChannel(candidate, endpoint?.endpoint?.sessionPins.orEmpty())

                // 可选 SRP-6a：仅当调用方显式提供 srp_code（对端开了 --require-code）才握手。
                // 走信令的默认路径不握手——配对码已由 lookup 消费，native 客户端同样不握手。
                val codeForSrp = srpCode
                if (!codeForSrp.isNullOrEmpty()) {
                    when (val result = sess.srpHandshake(codeForSrp)) {
                        is SessionClient.SrpResult.Ok -> { /* 握手通过，才允许进入输入路径 */ }
                        is SessionClient.SrpResult.Failed ->
                            throw IOException("SRP 握手失败：${result.reason}")
                    }
                }

                val sessionRef = sess
                val echo = sessionRef.startEchoLoop(
                    onEcho = { text -> runOnUiThread { onEchoReceived(text) } },
                    onError = { e ->
                        // 读循环死了 = 这条会话结束了（socket 被中止、对端消失、系统在后台
                        // 掐断网络）。修复前这里只改一行小字：画面停在最后一帧、连接状态还写着
                        // 「已连接」，用户看到的就是「会话中途画面丢失」且毫无提示 ——
                        // 真机上（MIUI）切后台 3 秒内就能复现，见
                        // reports/evidence/realdevice/20261127/screen-loss/README.md §6。
                        val detail = e.message ?: e.javaClass.simpleName
                        Log.w(TAG, "session read loop died: ${e.javaClass.simpleName}: $detail")
                        runOnUiThread {
                            if (connected) {
                                leaveSession()
                                showError("会话已断开：$detail（对端是单会话模型，重新连接需要新的配对码）")
                            }
                        }
                    },
                )

                val sigRef = sig
                runOnUiThread {
                    signaling = sigRef
                    session = sessionRef
                    echoThread = echo
                    enterRealSession(host, port, sigRef, ping, lookup, candidate)
                }
            } catch (e: Exception) {
                try { sess?.close() } catch (_: Exception) { }
                try { sig?.close() } catch (_: Exception) { }
                runOnUiThread {
                    decoderSlot.release()
                    busy = false
                    val detail = e.message ?: e.javaClass.simpleName
                    // 界面文案之外补一行日志：UI 在锁屏/无人值守时看不到，事后排查只能靠 logcat。
                    Log.w(TAG, "connect failed: $detail")
                    showError("连接失败：$detail${mismatchHint(host, port)}")
                    renderState()
                }
            }
        }.apply { name = "nycdesk-connect"; isDaemon = true }.start()
    }

    /**
     * 建立 P2P 会话通道：有 session_pins 就走 TLS 1.3 + pin（轮换期逐条试），
     * 没有就**显式明文**——不拿信令的 pins 顶替（那是另一张证书，用它校验等于没校验）。
     *
     * 返回前把实际传输方式写进 [sessionTransportLabel]，界面直接显示它。
     */
    private fun connectSessionChannel(candidate: Candidate, pins: List<String>): SessionClient {
        if (pins.isEmpty()) {
            Log.w(TAG, "会话身份未配置：endpoint 缺少 session_pins，会话通道走明文（无法校验被控端）")
            sessionTransportLabel = "明文（会话身份未配置）"
            return SessionClient(candidate.addr, candidate.port).also { it.connect() }
        }
        var lastPinError: Exception? = null
        for (pin in pins) {
            val client = SessionClient(candidate.addr, candidate.port, pinHex = pin)
            try {
                client.connect()
                sessionTransportLabel = "TLS ${client.negotiatedProtocol ?: "?"} · pin 已校验"
                return client
            } catch (e: Exception) {
                try { client.close() } catch (_: Exception) { }
                if (!isPinMismatch(e)) throw e
                lastPinError = e
            }
        }
        throw lastPinError ?: IOException("会话通道 TLS 建链失败")
    }

    /** TLS 的 pin 不符在 SSLHandshakeException 里，也可能直接是 CertificateException，两种都要认。 */
    private fun isPinMismatch(e: Throwable): Boolean {
        var current: Throwable? = e
        while (current != null) {
            if (current.message?.contains("TLS_PIN_MISMATCH") == true) return true
            current = current.cause
        }
        return false
    }

    private fun enterRealSession(
        host: String,
        port: Int,
        sig: SignalingClient,
        ping: Reply.Ping,
        lookup: Reply.Lookup,
        candidate: Candidate,
    ) {
        busy = false
        connected = true
        connectPane.visibility = View.GONE
        sessionPane.visibility = View.VISIBLE
        val rtt = (ping.serverAtMs - ping.sentAtMs).coerceAtLeast(0)
        val srpLabel = when (sig0SrpState()) {
            true -> " · SRP-6a 已验"
            false -> " · SRP 失败"
            null -> ""
        }
        // 两段传输各自如实报：信令（TLS+链+pin）与会话通道（TLS+pin）。
        // 会话通道的协议版本取自这次握手的实际结果，不是写死的"TLS"字样。
        sessionMeta.text =
            "$host:$port · 信令 TLS ${sig.negotiatedProtocol ?: "?"} · pin 已校验(${sig.verifiedPin?.take(12)}…) · " +
            "设备 ${lookup.deviceId} · P2P $sessionTransportLabel ${candidate.addr}:${candidate.port} · RTT ${rtt}ms" +
            "$srpLabel$identityLabel"
        // 屏表：空/单屏时选择器整行隐藏，输入 display_id 保持 0（与既有行为一致）；
        // 多屏时把上次的选择下发给被控端，并让每条输入带上同一个 id。
        applyDisplays(lookup.displays)
        session?.displayId = selectedDisplayId
        if (selectedDisplayId != 0) {
            session?.requestDisplay(selectedDisplayId)
        }
        // PARTIAL 文案已由 buildSessionPane 设置，首帧真正上屏前保持不动。
        coordReadout.text = "坐标：—  ·  已连接  ·  已发送 0 / 回显 0"
        startVideoDecoder()
        renderState()
        Toast.makeText(this, "已连接（真实握手）", Toast.LENGTH_SHORT).show()
    }

    /**
     * 挂接媒体帧回调并启动解码器。SurfaceView 的 surface 可能尚未创建，
     * 用 SurfaceHolder.Callback 在 surfaceCreated 时再 configure MediaCodec。
     */
    private fun startVideoDecoder() {
        val sess = session ?: return
        firstFrameRendered = false
        sess.onFrame = { frame ->
            // 解码器可能正在重建（surface 刚回来）：这一帧直接丢，等新解码器起来后由下一个
            // IDR 接上，而不是把帧塞进一个已经不存在的解码器。
            decoderSlot.current()?.submit(frame)
            val n = sess.frameCount
            if (n == 1 || n % 10 == 0) {
                runOnUiThread {
                    videoStats.visibility = View.VISIBLE
                    videoStats.text = "收帧 $n · 丢弃 ${sess.droppedFrames}"
                }
            }
        }
        val holder = videoSurface.holder
        if (!videoSurfaceCallbackBound) {
            // 回调只挂一次：每次 startVideoDecoder 都 addCallback 会在多次会话里越积越多。
            videoSurfaceCallbackBound = true
            holder.addCallback(object : SurfaceHolder.Callback {
                override fun surfaceCreated(h: SurfaceHolder) {
                    Log.i(TAG, "video surface created")
                    launchDecoder(h.surface)
                }
                override fun surfaceChanged(h: SurfaceHolder, f: Int, w: Int, ht: Int) {}
                override fun surfaceDestroyed(h: SurfaceHolder) {
                    // surface 销毁 = 绑在它上面的解码器必须拆。这一行就是「切后台再回来画面
                    // 永久黑」的修复：旧实现这里是空的，回前台拿到的新 surface 又被
                    // `videoDecoder != null` 挡在门外，解码器于是继续往失效的 surface 上渲染。
                    //
                    // 只按 key 拆：换 surface 时「新的 created」可能先于「旧的 destroyed」投递，
                    // 无条件 release() 会把刚建好的解码器一起拆掉（真机第二轮实测过这个乱序）。
                    val destroyed = h.surface
                    runOnUiThread {
                        Log.i(TAG, "video surface destroyed: release if bound")
                        decoderSlot.releaseIf(destroyed)
                    }
                }
            })
        }
        if (holder.surface != null && holder.surface.isValid) {
            launchDecoder(holder.surface)
        }
    }

    private fun launchDecoder(surface: android.view.Surface) {
        runOnUiThread {
            if (!connected) return@runOnUiThread
            // key 直接用 surface 对象本身：同一块 surface 稳定，系统重建后一定不同，
            // 且没有哈希碰撞风险。acquire 只在「没有解码器」或「换了 surface」时真正创建。
            if (decoderSlot.acquire(surface) {
                VideoDecoder(
                    surface = surface,
                    onFirstFrame = {
                        runOnUiThread {
                            firstFrameRendered = true
                            videoPlaceholder.visibility = View.GONE
                            sessionMeta.text = (sessionMeta.text.toString() + " · 画面已上屏")
                        }
                    },
                    onError = { msg -> runOnUiThread { showError("画面解码失败：$msg") } },
                    // 真实尺寸由解码器从输出格式里取（含 crop），这里只负责喂给几何状态。
                    onVideoSizeChanged = { size -> runOnUiThread { onRemoteVideoSize(size) } },
                ).also { it.start() }
            }) {
                Log.i(TAG, "video decoder created for new surface")
            }
        }
    }

    /**
     * 远端画面尺寸变化：换分辨率、换被控端都走这里。
     *
     * 只改宽高比、保留缩放倍数（用户的缩放意图仍然有效），然后重排画面与采集板。
     */
    private fun onRemoteVideoSize(size: VideoSize) {
        if (remoteVideoSize == size) return
        remoteVideoSize = size
        viewport.setRemoteSize(size.width, size.height)
        refreshGeometry()
    }

    /**
     * 按当前几何重排视频 Surface：可见区域 = letterbox 后的内容矩形（黑边留在 videoBox 底色上）。
     *
     * 为什么不能继续用 MATCH_PARENT：那等于把画面拉伸填满控件，比例不对时人物会变形，
     * 而且一旦按内容矩形归一化落点，画面与落点又会各算一套。
     */
    private fun applyVideoGeometry() {
        val boxWidth = videoBox.width
        val boxHeight = videoBox.height
        if (boxWidth <= 0 || boxHeight <= 0) return
        val fit = viewport.fit(boxWidth.toDouble(), boxHeight.toDouble())
        val current = videoSurface.layoutParams as? FrameLayout.LayoutParams ?: return
        if (fit.isEmpty) {
            if (current.width != ViewGroup.LayoutParams.MATCH_PARENT) {
                videoSurface.layoutParams = FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT
                )
            }
            return
        }
        val width = fit.contentWidth.roundToInt()
        val height = fit.contentHeight.roundToInt()
        val left = fit.offsetX.roundToInt()
        val top = fit.offsetY.roundToInt()
        // 缩放后内容可能大于控件：负 margin + 父容器裁剪，等于把放大的画面「探出」可视区。
        if (current.width == width && current.height == height &&
            current.leftMargin == left && current.topMargin == top
        ) {
            return
        }
        videoSurface.layoutParams = FrameLayout.LayoutParams(width, height).apply {
            leftMargin = left
            topMargin = top
        }
    }

    /** 重排画面 + 刷新几何读数（帧尺寸与缩放倍数）。 */
    private fun refreshGeometry() {
        applyVideoGeometry()
        inputPad?.invalidate()
        val size = remoteVideoSize?.let { "${it.width}×${it.height}" } ?: "未知（按 16:9 摆放）"
        geometryLabel.text = String.format(
            Locale.US, "画面 %s · 缩放 %.1fx%s", size, viewport.scale,
            if (viewport.isPanned) " · 已偏移" else "",
        )
        resetZoomButton.visibility = if (viewport.isZoomed || viewport.isPanned) View.VISIBLE else View.GONE
        updatePointerGain()
    }

    /** 当前会话的 SRP 状态（null 表示未握手/无需握手）。 */
    private fun sig0SrpState(): Boolean? = session?.srpAuthenticated

    private fun enterSimulatedSession(host: String, port: Int) {
        connected = true
        connectPane.visibility = View.GONE
        sessionPane.visibility = View.VISIBLE
        sessionMeta.text = "$host:$port · 界面预览（模拟，未建立连接）· TLS 未协商 · pin 未校验"
        videoPlaceholder.text = "模拟画面占位（未建立真实连接）"
        coordReadout.text = "坐标：—  ·  模拟预览（未发包）"
        renderState()
    }

    private fun onEchoReceived(text: String) {
        val s = session ?: return
        coordReadout.text =
            "坐标：—  ·  已连接  ·  已发送 ${s.sentCount} / 回显 ${s.echoCount}\n回包：${text.take(90)}"
    }

    private fun leaveSession() {
        // 清空软键盘输入框，且必须静音：否则「清空」会被差异算法当成用户按了一串退格，
        // 在断开瞬间往远端灌 Backspace。
        // 监听器**不摘**：bridge 的回调每次都重新读 `session`，跨会话复用是安全的；
        // 摘掉反而会让下一次会话没有输入通道。
        softKeyboardBridge?.let { bridge ->
            softKeyboardField?.let { field -> bridge.muted { field.setText("") } }
        }
        softKeyboardField?.clearFocus()
        hideIme()

        connected = false
        resetLeftLatch()
        resetModifierLatch()
        echoThread?.interrupt()
        session?.close()
        signaling?.close()
        decoderSlot.release()
        echoThread = null
        session = null
        signaling = null
        firstFrameRendered = false
        // 断开会话就清掉几何：下一个被控端的分辨率与本次无关，留着旧比例会先摆错一帧。
        remoteVideoSize = null
        // 屏表同理：下一个被控端可能有完全不同的屏，留着旧的会让芯片指向不存在的屏。
        applyDisplays(emptyList())
        viewport.reset()
        refreshGeometry()
        videoPlaceholder.visibility = View.VISIBLE
        videoPlaceholder.text = "PARTIAL：等待远端 H.264 画面\n（收到完整帧并解码上屏后自动撤掉此提示）"
        videoStats.visibility = View.GONE
        videoStats.text = ""
        connectPane.visibility = View.VISIBLE
        sessionPane.visibility = View.GONE
        coordReadout.text = "坐标：—  ·  状态：未捕获"
        renderState()
        Toast.makeText(this, "已断开", Toast.LENGTH_SHORT).show()
    }

    private fun showError(message: String) {
        errorText.text = message
        errorText.visibility = View.VISIBLE
    }

    /** 收起系统软键盘（断开/切页时用，避免键盘悬在一个已关闭的会话上）。 */
    private fun hideIme() {
        val manager = getSystemService(INPUT_METHOD_SERVICE) as? InputMethodManager ?: return
        val token = softKeyboardField?.windowToken ?: currentFocus?.windowToken ?: return
        manager.hideSoftInputFromWindow(token, 0)
    }

    override fun onDestroy() {
        decoderSlot.release()
        inputExecutor.shutdownNow()
        super.onDestroy()
    }

    private fun showPane(controller: Boolean) {
        controllerPane.visibility = if (controller) View.VISIBLE else View.GONE
        controlledPane.visibility = if (controller) View.GONE else View.VISIBLE
        val active = Color.parseColor("#2F81F7")
        val inactive = Color.parseColor("#21262D")
        tabController.background = roundedBox(if (controller) active else inactive)
        tabControlled.background = roundedBox(if (controller) inactive else active)
    }

    private fun renderState() {
        connectButton.isEnabled = !busy && !connected
        previewButton.isEnabled = !busy && !connected
        showPane(controller = true)
        if (!connected) {
            connectPane.visibility = View.VISIBLE
            sessionPane.visibility = View.GONE
        }
    }
}
