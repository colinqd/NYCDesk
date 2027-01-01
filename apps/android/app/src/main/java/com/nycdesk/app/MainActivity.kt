package com.nycdesk.app

import android.app.*
import android.content.*
import android.content.res.*
import android.net.*
import android.os.*
import android.text.*
import android.util.Log
import android.view.*
import android.widget.*
import com.nycdesk.app.capture.*
import com.nycdesk.app.connect.*
import com.nycdesk.app.crypto.*
import com.nycdesk.app.files.*
import com.nycdesk.app.input.*
import com.nycdesk.app.media.*
import com.nycdesk.app.net.*
import com.nycdesk.app.net.host.*
import com.nycdesk.app.protocol.*
import com.nycdesk.app.session.*
import com.nycdesk.app.session.state.*
import com.nycdesk.app.view.*
import java.util.*
import java.util.concurrent.*
import java.util.concurrent.atomic.*

/**
 * NYCDesk Android 入口（主控端与被控端共用）。
 *
 * 主控端：直连（[DirectLink]）或经信令服务器（[SignalingClient]）建立会话；会话通道是
 * TLS 1.3 首选、1.2 回退 + SRP-6a（[SessionClient]），承载视频/摄像头/音频、键鼠与文本输入、剪贴板、
 * 文件传输与文件管理、远程解锁与锁屏控制。
 * 被控端：前台服务 + [HostEngine] 监听端口（直连）或注册到信令服务器，推屏幕画面、
 * 接收输入注入；摄像头/音频请求按能力如实回绝。
 *
 * 纪律：
 *   - 能力位如实上报（如被控端麦克风/摄像头未交付时 `AUDIO_SUPPORTED=false`），不伪造成功；
 *   - "界面预览（模拟）"始终标注为模拟，不建连接、不发包；
 *   - 连接失败如实写入 errorText，不显示假的"已连接"；
 *   - 界面结构是「角色 × 连接方式」，判断集中在 [ConnectScreen]（纯 Kotlin）。
 *
 * 本文件只留状态字段、生命周期、事件接线与 `isXxxInitialized` 转发；按内聚拆出的扩展函数在
 * 同包的 `MainActivity*.kt`（Camera / ClipboardFiles / Connect / Dialogs / Dock / Input / Pages /
 * Session / Settings / Video / Constants）。
 */
class MainActivity : Activity() {
    // 角色与连接方式：界面只改这两个值，摆什么由 ConnectScreen.plan() 决定。
    // 角色现在由当前页决定（主控端 / 被控端两页各一份），不再是同一屏上的两张卡片。
    internal val selectedRole: ConnectScreen.Role
        get() = if (currentPage == AppShell.Page.CONTROLLED) {
            ConnectScreen.Role.CONTROLLED
        } else {
            ConnectScreen.Role.CONTROLLER
        }
    internal var selectedMode = ConnectScreen.Mode.SIGNALING

    /// 被控端那一页的分段（与本端能力无关：两段都只能"看解释"，不能真的选起来连）。
    internal var controlledMode = ConnectScreen.Mode.DIRECT
    internal lateinit var modeSegmented: Ui.Segmented
    internal lateinit var modeTagline: TextView
    internal lateinit var directGroup: LinearLayout
    internal lateinit var signalingGroup: LinearLayout
    internal lateinit var capabilityNotice: TextView
    internal lateinit var altButton: TextView
    // 直连（无信令）：已保存目标的**下拉** + 配对码。连接目标只来自下拉（NYCD-186 简化：
    // 地址/端口两个输入框与下拉描述的是同一件事，留着就必然对不上）。
    internal lateinit var directDropdown: DropdownPicker
    internal lateinit var directCodeInput: EditText

    /**
     * 端点摘要（来源 / 这次用的身份 / 地址）。它以前长在「详情」卡里，现在只在连接开始时
     * 写进连接日志 —— 用户找「到底连的是哪台、身份从哪来」时看的那一处。
     */
    internal var endpointSummary: String = ""

    /**
     * 会话通道的服务端 pin（被控端叶子证书 SPKI）。
     *
     * 与信令那条 pin 分开是刻意的：生产里信令服务器与被控端各一张证书，合成一个输入框
     * 就只能覆盖其中一跳，而缺的那一跳正是媒体与键鼠所在的通道。
     */
    internal lateinit var sessionPinInput: EditText
    internal lateinit var connectButton: TextView
    internal lateinit var previewButton: TextView
    internal lateinit var errorText: TextView
    /** 连接中/失败时的那一行：这一级叫什么、连的是谁。见 [ConnectProgress]。 */
    internal lateinit var connectStatus: TextView

    /** 失败时停在哪一级；成功/重连时重置。 */
    internal var connectStage: ConnectStage = ConnectStage.PREPARE

    /**
     * 直连身份（每 `host:port` 一条 pin）。落盘在 SharedPreferences 的 `direct_pins`。
     *
     * lazy 而不是 onCreate 里赋值：`getSharedPreferences` 在 attach 之后才可用，
     * 而字段初始化早于 onCreate。
     */
    internal val directPins: DirectPinStore by lazy {
        DirectPinStore(object : DirectPinStore.PinStorage {
            private val prefs get() = getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
            override fun read(): String? = prefs.getString(KEY_DIRECT_PIN, null)
            override fun write(text: String) {
                prefs.edit().putString(KEY_DIRECT_PIN, text).apply()
            }
        })
    }

    /**
     * 直连这条路上会碰到的三种"外面的东西"（NYCD-163）。
     *
     * 为什么要有这一层：`DirectLink` 的价值是「直连绝不建信令连接」这条结构保证 ——
     * 它只能通过这个接口拿到信令客户端，而它根本不调用 `signaling`（单测用一个
     * 一被调用就 fail 的桩把这件事钉住）。接线散在 Activity 里的话，这条保证就退化成
     * 「我在日志里没看到」。
     */
    internal val connectFactory = object : DirectLink.ConnectionFactory {
        override fun signaling(host: String, port: Int, trust: SignalingTrust): SignalingClient =
            SignalingClient(host, port, trust)

        override fun presentedPin(target: DirectAddress.Target): String =
            DirectProbe.identity(
                target.host,
                target.port,
                // 只传拨号预算：等 TLS 那一跳另有预算（DirectProbe.HANDSHAKE_TIMEOUT_MS），
                // 以前这里把 2 s 的拨号预算当成了握手读预算，宿主刚重启时首次连接必被误判超时。
                connectTimeoutMs = CandidateRouting.LAN_DIAL_TIMEOUT_MS,
            )

        override fun session(
            target: DirectAddress.Target,
            pinHex: String,
            pairingCode: String,
        ): SessionChannel.Opened = SessionChannel.open(
            // kind=host：选路层据此判「直连」，与信令 lookup 下发的宿主候选同一口径。
            candidate = Candidate(target.host, target.port, "tcp", "host", 0),
            configuredPins = emptyList(),
            typedPin = pinHex,
            fromLookup = null,
            pairingCode = pairingCode,
            allowPlaintext = DevTrust.allowPlaintext(),
            directConnectTimeoutMs = CandidateRouting.LAN_DIAL_TIMEOUT_MS,
        )
    }

    // 会话页控件
    internal lateinit var sessionPane: View
    internal lateinit var sessionMeta: TextView
    /// 常驻的「未加密」标识（仅调试明文会话可见，见 connectSessionChannel）。
    internal lateinit var unencryptedBadge: TextView
    /// 画面 + 输入面合成一体的舞台：既是显示区，也是触摸面。
    internal lateinit var stage: FrameLayout
    internal lateinit var videoSurface: SurfaceView
    internal lateinit var videoPlaceholder: TextView
    internal lateinit var videoStats: TextView
    internal lateinit var geometryLabel: TextView
    /// 顶部状态条（帧尺寸/缩放 + 收帧计数）：**调试读数**，默认整条不占位，跟着诊断开关走。
    internal lateinit var statusStrip: LinearLayout
    internal lateinit var coordReadout: TextView

    // ---- 底栏 / 抽屉（NYCD-142：重建归类与布局）----
    //
    // 改前是「两条条 + 四块各自记锚点的浮窗」：工具条能拖能收，控制面板、信息面板、文件面板、
    // 输入条各有一个归一化锚点 —— 横竖屏各摆一次就必然互相压。现在只剩**一个**常驻底栏与
    // **一块**面板几何（同一时刻只开一块），见 [SessionDock] 与 [SessionOverlay]。

    /// 常驻底栏本体，以及它的槽位视图（槽位 id → 整块 / 图标 / 小字）。
    internal var dock: LinearLayout? = null
    internal val dockSlots = LinkedHashMap<String, View>()
    internal val dockSlotLabels = LinkedHashMap<String, TextView>()
    internal val dockSlotIcons = LinkedHashMap<String, ImageView>()

    /// 第二行快捷动作（5 枚，与「更多」抽屉同一分发）：整行可折叠，默认展开，状态记在 prefs。
    internal var dockQuickExpanded = true
    internal var dockQuickRow: LinearLayout? = null
    internal var dockCollapse: TextView? = null
    internal val dockQuickTiles = LinkedHashMap<String, View>()
    internal val dockQuickValues = LinkedHashMap<String, TextView>()

    /// 底栏在屏幕上的位置（归一化，与鼠标面板同一套 [ToolbarAnchor]）与「正在拖」标志。
    ///
    /// 用户 2026-12-05 的原话是「1页面的菜单栏应该可以随意拖动」。存归一化而不是像素的理由
    /// 与 [FloatingToolbar] 里那条一样：像素只在当次的方向/分辨率里成立，转屏后会跑到屏外。
    /// 落盘（[KEY_DOCK_ANCHOR]）而不是只记在内存：用户挪开它是为了不挡画面，重进会话又跳回
    /// 右下角就等于每次都要重新挪一遍。
    internal var dockAnchor: ToolbarAnchor = DOCK_ANCHOR_DEFAULT
    internal var dockDragging = false

    /// 摄像头 / 麦克风两个开关的状态（`session/MediaSwitch.kt`，纯 Kotlin + JVM 单测）。
    internal val mediaSwitches = MediaSwitches()

    /**
     * 会话控制页的五条通道（COL-267）：默认全关、各自独立、只认回执。
     *
     * 它与 [mediaSwitches] **共用同一份**摄像头/麦克风状态：控制页写着「声音 已开」而进画面后
     * 底栏写着「声音」，就是同一个会话两份真相。画面与文件是本地动作（起解码器 / 开面板），
     * 没有对应的协议消息，由 [controlLink] 落成界面动作。
     */
    internal val sessionControl = SessionControl(mediaSwitches)

    /**
     * 摄像头 / 麦克风 / 对方外放的发送端：判据是**会话引用本身**，不是另存的一份「已连接」。
     *
     * 与 [mediaSwitches] 一样由控制页与底栏共用，所以同一个会话在哪个页面点都是同一条结论。
     */
    private val mediaLink = SessionMediaLink { session }
    internal lateinit var controlPane: View
    internal lateinit var controlMetaText: TextView
    internal lateinit var controlNotice: TextView
    internal val controlTiles = mutableMapOf<ControlLane, LinearLayout>()
    internal val controlTileLabels = mutableMapOf<ControlLane, TextView>()
    internal val controlTileHints = mutableMapOf<ControlLane, TextView>()

    /** 每一行右侧的系统开关（通道状态只认回执，这里只反映状态）。 */
    internal val controlSwitches = mutableMapOf<ControlLane, android.widget.Switch>()

    /** 「更多」抽屉里隐私屏区的两枚开关（NYCD-468）：默认开，状态由状态机刷新。 */
    internal var privacyBlockInputSwitch: android.widget.Switch? = null
    internal var privacyMuteLinkSwitch: android.widget.Switch? = null

    // 远端目录（schema_rev 30，NYCD-234）：控制页「文件」卡里的浏览区。
    // barButton 返回的是 TextView（自绘圆角按钮），所以这里不能声明成 Button。
    internal var remoteBrowser: RemoteFileBrowser? = null

    /** 远端写操作能力层（会话建立时挂上；断开即失效）。 */
    internal var fileOps: FmRemoteOperations? = null

    /** 画面页的解码器/光标通道声明状态：每段会话起一次，断开复位，重连按断开时所在页恢复。 */
    internal val pictureSession = PictureSessionState()

    /** `host_audio` 的 seq 是必填回显键；每次请求自增（被控端只拿它对应回执）。 */
    private var hostAudioSeq: Long = 0

    /**
     * 远端音频的播放器（schema_rev 24）：自己的线程、自己的抖动缓冲。
     *
     * 为什么状态不在这里再存一份：开/关/被拒由 [MediaSwitches.audio] 一处持有（只认被控端的
     * `audio_state`）。这里只管"解码器起来没有"与"每秒真的播出去几帧" —— 后者是 MediaSwitch
     * 显示 "声音 N/s" 的来源，也是"收到包但一点声音没有"唯一能看见的地方。
     */
    internal val audioPlayer = AudioPlayer()
    internal var audioAscReady = false
    internal var audioLastPlayed = 0L

    /// 「开着但没有声音」的判据（三种成因分开说，见 [AudioPlaybackWatch]）。
    internal val audioWatch = AudioPlaybackWatch()

    /// 这一轮播放开始的时刻（`elapsedRealtime`；0 = 没在播）。
    internal var audioStartedAtMs = 0L

    /// 音频诊断行的节拍计数（每 5 拍打一行，避免每秒刷屏）。
    internal var audioDiagTicks = 0

    // ---- 摄像头浮窗（2026-12-14：整个会话唯一一块画布，可拖动/可缩放/位置持久化）----
    //
    // 摄像头是**第二路视频流**（stream_id=1），与桌面共用一条通道但各自组帧。它的解码器与
    // Surface 都独立于桌面那一块：换桌面分辨率/重建桌面解码器不许影响它，反之亦然。
    internal lateinit var cameraCanvas: CameraCanvasView

    /** 浮窗外层：标题条 + × / 复位 + 画面。拖动与 pinch 都落在它身上。 */
    internal lateinit var cameraWindow: FrameLayout

    /** 浮窗当前位置与宽度（按可视区比例存，见 [CameraWindowLayout]）。 */
    internal var cameraWindowPlace = CameraWindowPlace(0f, 0f, 0f)

    /** 画面真实宽高比：窗口高度由它推出，所以缩放不会把画面拉变形。 */
    internal var cameraAspect = CameraWindowLayout.DEFAULT_ASPECT

    // ---- 远端桌面（不是摄像头）的截图/录屏：用户 2026-12-15 明确要求的语义 ----
    /** 桌面流的 SPS/PPS：录像的 avcC 要靠它，缺了就是「放不出来」的 MP4。 */
    internal val desktopSets = com.nycdesk.app.protocol.ParameterSetCache()
    /** 桌面录屏器（null = 没在录）。 */
    // R-16 第 2 步：两块录制器（远端桌面 / 摄像头）的状态与起停搬进 `capture/RecorderHost`。
    // 宿主能力同样用匿名对象转发（理由同第 1 步：不改类声明，detekt 基线才不会被记成"新告警"）。
    private val recorderUiHost: RecorderUiHost = object : RecorderUiHost {
        override val context: Context get() = this@MainActivity
        override fun postUi(block: () -> Unit) {
            runOnUiThread(block)
        }
        override fun showError(text: String) {
            this@MainActivity.showError(text)
        }
        override fun toast(text: String, long: Boolean) {
            Toast.makeText(this@MainActivity, text, if (long) Toast.LENGTH_LONG else Toast.LENGTH_SHORT).show()
        }
        override fun requestKeyframe() {
            this@MainActivity.requestKeyframe()
        }
        override fun screenInput(): RecorderInput? {
            val size = remoteVideoSize ?: return null
            val sets = desktopSets.snapshot() ?: return null
            return RecorderInput(size, sets)
        }
        override fun cameraInput(): RecorderInput? {
            if (!mediaSwitches.camera.isOn) return null
            val size = cameraLastSize ?: return null
            val sets = session?.cameraSets ?: return null
            return RecorderInput(size, sets)
        }
        override fun renderCameraRecord(ui: CameraRecordUi) {
            if (!::cameraRecordButton.isInitialized) return
            cameraRecordButton.text = ui.text
            cameraRecordButton.isEnabled = ui.enabled
            cameraRecordButton.contentDescription = ui.description
        }
        override fun renderScreenRecord(ui: SessionDock.RecordUi) = applyScreenRecordUi(ui)
    }

    internal val recorderHost = RecorderHost(recorderUiHost)
    /** 会话期的部分唤醒锁：屏幕熄灭后 CPU 不许睡，否则心跳线程停摆、对端 9s 判死。 */
    internal var sessionWakeLock: android.os.PowerManager.WakeLock? = null

    /** 整块会话层（画面页与控制页的父容器）：浮窗挂在这里，两个页面都看得到。 */
    internal lateinit var sessionHost: FrameLayout
    private val cameraDecoderSlot = DecoderSlot<VideoDecoder> { decoder -> decoder.close() }

    /**
     * 画布的帧分发口：只交给当前绑着的解码器，不看任何页面/窗口的可见性（NYCD-263）。
     *
     * 改前这里判的是「画面页那块浮动小窗是否可见」，于是「帧到不到画布上」取决于**另一个
     * 页面**上的一个 View；它在控制页上的取值只是一个巧合的布尔值，没有任何东西保证。
     */
    internal val cameraPlayback = CameraPlayback(cameraDecoderSlot)
    internal var cameraFirstFrame = false
    internal var cameraShownFrames = 0L
    internal var cameraStartedAtMs = 0L
    internal var cameraProblem = ""
    internal var cameraLastSize: VideoSize? = null
    internal lateinit var cameraTitle: TextView
    internal lateinit var cameraRecordButton: TextView

    /// 同一时刻最多一块面板开着；它也是「哪块可见」的唯一来源。
    internal var overlay = SessionOverlay.NONE

    /// 两块抽屉（更多 / 详情）：共用 [SessionDockLayout.sheet] 这一块几何。
    internal var moreSheet: LinearLayout? = null
    internal var detailSheet: LinearLayout? = null

    /// 键盘面板（COL-265）：**不**走 [SessionDockLayout.sheet] —— 它有自己的锚点，可拖到任意位置。
    internal var keyboardPanel: KeyboardPanelView? = null

    /// 直连文本输入（C 融合第二步）：开着时点画面弹系统 IME、上屏差分实时发往被控端，键盘面板降级为缓冲模式。
    internal var keyboardDirect = false
    internal val directIme = DirectImeBridge()
    internal var directImeField: EditText? = null
    internal var directBar: ModifierBarView? = null
    internal var directMuted = false
    /// 直连焦点探测：本会话用户点过画面 = 被控端焦点有落点（false 时弹键盘先提示先点窗口）。
    internal var directFocusKnown = false

    /// 直连配对码按端点留存（457 一轮反馈：首次配对成功后免码）。码不进日志。
    /// 惰性构造：字段初始化器跑在 Activity attach 之前，那时 getSharedPreferences 还不能调
    /// （2026-12-29 真机：构造期调用直接 NPE 崩启动，自动化第一枪抓到的）。
    internal val directCodeStore: DirectCodeStore by lazy { DirectCodeStore(prefs()) }

    /// 抽屉里每一行的整行视图与「当前值」：状态只从状态机推、只经 [setDockRowValue] 落字。
    internal val dockRows = LinkedHashMap<String, View>()
    internal val dockRowValues = LinkedHashMap<String, TextView>()

    /// 详情抽屉里的读数（画面 / 链路 / 丢弃 / 目标屏）：1Hz 刷新，**不跟帧走**。
    internal var infoText: TextView? = null
    internal val infoRate = LinkRate()
    internal val infoTicker = Handler(Looper.getMainLooper())

    /// 诊断读数（顶上那条调试读数 + 详情里的连接详情块）：跨会话记住，与哪块面板开着无关。
    internal var diagReadout = DiagReadout()

    // 文件传输（NYCD-141）：入口是控制页「文件」整行（NYCD-494 起传输区画在文件管理页里）。
    // 入口必须**一级可见** —— 用户 2026-12-04 的要求原话是「不许藏在菜单里」。
    internal var fileTransfer: FileTransferController? = null
    /** 剪贴板延迟渲染状态机（schema_rev 34）。一条会话一个，与 SessionClient 同寿。 */
    @Volatile internal var clipboard: ClipboardChannel? = null
    internal var clipboardPoller: Thread? = null

    /**
     * 当前这条会话的独立文件通道（schema_rev 33）。
     *
     * 为什么必须存下来：每次收到 `file_channel` 公告都会新建一条 transport，旧的不 close
     * 就留下活着的心跳线程与 socket；旧连接晚些断开时还会把已经切到新通道的 active
     * 打回会话通道（F-07）。[fileChannelGeneration] 让旧公告的拨号线程/回调晚到时自动失效。
     */
    internal val fileChannelLock = Any()
    @Volatile internal var fileChannelTransport: FileChannelTransport? = null
    internal val fileChannelGeneration = AtomicLong(0)
    // R-16 第 1 步：面板与全屏页的接线搬进 `files/`（FilePaneController / FileManagerPageController）。
    // 两个 lazy 是有意的：它们要用 `ui` 与 `pageHost`，而那两样在 onCreate 里才建。
    //
    // 宿主能力用匿名对象转发，而不是让 MainActivity 直接 implements：`detekt-baseline.xml` 里
    // LargeClass / TooManyFunctions 两条的签名就是 `MainActivity : Activity`，改类声明会让它们
    // 对不上、变成"新告警"——那不是新问题，是记账方式变了。转发对象也把"Activity 对外借了什么"
    // 显式列成一张清单。
    private val filePaneHost: FilePaneHost = object : FilePaneHost {
        override fun dp(value: Int): Int = this@MainActivity.dp(value)
        override fun postUi(block: () -> Unit) {
            runOnUiThread(block)
        }
        override fun startPickFile(intent: Intent, requestCode: Int) {
            startActivityForResult(intent, requestCode)
        }
        override fun transferController(): FileTransferController? = fileTransfer
        override val fileExecutor: ExecutorService get() = fileIo
        override fun fileRejection(detail: String) {
            // 同一条原因只上报一次：传输快照每次变化都会重画，重复上报会把控制页的说明刷成噪声。
            if (sessionControl.fileProblem == detail) return
            sessionControl.onFileRejected(detail)
        }
        override fun onFilePaneUpdated() {
            applyControlUi()
        }
    }

    private val fileManagerHost: FileManagerPageHost = object : FileManagerPageHost {
        override val filePaneHostView: FrameLayout get() = pageHost
        override fun remoteBrowserOrNull(): RemoteFileBrowser? = remoteBrowser
        override fun remoteOpsOrNull(): FmRemoteOperations? = fileOps
        override fun note(text: String) {
            this@MainActivity.note(text)
        }
        override fun onFilesPageOpened() {
            sessionControl.files.onOpened()
        }
        override fun onFilesPageClosed() {
            sessionControl.files.onClosed()
            applyControlUi()
        }
    }

    internal val filePane: FilePaneController by lazy {
        FilePaneController(filePaneHost, this, { openFileManager() }) { pasteRemoteClipboard() }
    }
    internal val fileManagerPage: FileManagerPageController by lazy {
        FileManagerPageController(fileManagerHost, this, ui, { filePane.transferSection() }) {
            filePane.pickForSend()
        }
    }
    /// SAF 选文件后的打开 + 建源在后台线程做：`openFileDescriptor` 是 I/O，主线程碰它就是
    /// 一次 StrictMode 违规（NYCD-100 的同一类病）。
    private val fileIo: ExecutorService = Executors.newSingleThreadExecutor { r ->
        Thread(r, "nycdesk-file-io").apply { isDaemon = true }
    }
    // 被控端设备 id（短指纹显示用）：扫码/配对回包里拿到，断开就清。
    internal var peerDeviceId: String? = null
    // COL-86：「发出过 down、还没 up」的远端按键账本。任何中断都靠它判断要不要清空远端。
    internal val remoteKeys = RemoteKeyLatch()
    internal var diagInfoBlock: LinearLayout? = null

    /// 屏幕方向偏好（自动/强制横/强制竖 + 是否钉住当前）。只在本次会话里有效，不跨启动；
    /// 抽屉里那一行直接显示当前规则。启动一律竖屏见 [snapLaunchToPortrait]。
    internal var orientationState: OrientationState = OrientationState()

    /// 冷启动那一下的竖屏请求还没被 [releaseLaunchSnap] 撤销（只在这个窗口里压过传感器）。
    internal var launchSnapPending = false

    /// 滚轮灵敏度（0.5–3.0，1.0 = 原始手感）。落盘，滑杆在「更多」抽屉的最后一行。
    internal var wheelSensitivity: Float = WheelFeel.DEFAULT_WHEEL_SENSITIVITY

    /// 半透明滚轮条（NYCD-485）：贴右缘中段，上下拖动滚动、点上下半各一格；默认开，跨会话记住。
    internal var wheelBar: WheelBarView? = null
    internal var wheelBarEnabled: Boolean = true

    /// 灵敏度那一行的读数与滑杆（只在「更多」展开时可见）。
    internal lateinit var sensitivityLabel: TextView
    internal lateinit var sensitivityBar: SeekBar

    /// 远端锁屏 / 隐私屏（schema_rev 12）。
    ///
    /// 状态机单独成类（`session/RemoteControlState.kt`，纯 Kotlin + JVM 单测）：这个功能
    /// 有两处「看起来对」的错法——锁屏后让用户以为断线了、隐私屏降级却报成功——都只有把
    /// 判断从点击回调里挪出来才钉得住。
    internal val remoteControl = RemoteControlState(
        nowMs = { SystemClock.elapsedRealtime() },
        ackGuardMs = RemoteControlState.PRIVACY_ACK_GUARD_MS,
        log = { line -> Log.i("NYCDESK", line) },
    )

    /**
     * 远程解锁的界面状态机（`session/RemoteUnlockState.kt`，纯 Kotlin + JVM 单测）。
     *
     * 三者分开是刻意的：锁屏/隐私屏回答「远端现在是不是锁着」，解锁回答「这次口令的结论」，
     * 服务开关回答「被执行端允许执行吗」。混成一个状态，界面就会出现「按钮写着可解锁、
     * 实际服务已停」这种只能靠重连自愈的不一致。
     */
    internal val remoteUnlock = RemoteUnlockState()
    internal var remoteNotice: TextView? = null

    /**
     * 记住的锁屏密码（功能 1）：密文在 SharedPreferences，密钥在 AndroidKeyStore。
     *
     * 只在「点解锁发出去」到「收到 ack」之间持有这一次的明文（[pendingUnlockPassword]），
     * 收到结论立刻清零；磁盘上永远只有密文。开关关掉时 [UnlockSecretStore] 自己会清。
     */
    internal val unlockSecrets: UnlockSecretStore by lazy {
        UnlockSecretStore(
            KeystoreUnlockCodec(),
            SharedPrefsSecretSink(getSharedPreferences(PREFS_NAME, MODE_PRIVATE)),
        ) {
            getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
                .getBoolean(UnlockSecretSettings.KEY, UnlockSecretSettings.default())
        }
    }

    /**
     * 本次在途解锁的口令（可擦持有者，仅用于成功之后写回 Keystore）。
     *
     * 收到 ack、发送失败、35s 超时、以及会话结束（断线/主动断开）都必须清零 —— 会话结束时
     * pendingSeq 已被 onSessionEnded 清掉，迟到的 ack 与超时都会被状态机拒绝，所以清理不能
     * 只挂在结论路径上（NYCD-474 F3）。
     */
    internal val pendingUnlockPassword = PendingSecret()

    /// 边缘自动平移：当前推力与最近一次指尖上报时刻（手指停住就不推）。
    internal var edgePanPush = EdgeAutoPan.Push()
    private var edgePanLastMs = 0L
    internal var edgePanScheduled = false
    internal var overscrollScheduled = false

    /// 最近一次单指位置（输入面像素，即 stage 坐标）：诊断日志与「按指尖位置重算推力」都要它。
    internal var lastTrackX = 0f
    internal var lastTrackY = 0f

    /// 方向、诊断与指针模式的当前值都落在「更多」抽屉的那几行上（[setDockRowValue]），
    /// 不再各有一颗常驻按钮 —— 改前那几颗正是在画面上抢位置的那一批。

    // 「诊断」现在只有一个开关：`diagReadout`（顶上那条读数 + 详情里的连接详情块 + 边缘平移日志）。
    // 改前另有 gestureDiag 一个字段，但它从来没被置真过（只读不写），等于一个永远关着的开关 ——
    // 一并删掉，少一处「看起来能开、其实开不了」的东西。

    /// 鼠标面板正在被手指拖动。拖动期间禁止按锚点重排 —— 否则 stage 的 layout 回调会
    /// 在每个 MOVE 之后把面板拽回原位，手感是「怎么拖都不动」（真机踩过）。
    /// 底栏同理（[dockDragging]）：两者都走同一个拖动安装器 [installAnchoredDrag]，
    /// 区别只在「怎么起步」——鼠标面板越过 slop 就拖，底栏要先长按（整条都是按钮，见那个函数的注释）。
    // ---- 页面骨架（规格 §2）：顶栏 / 页面 / 底部导航 / 状态条 ----
    //
    // 进入会话时三件固定件一起隐藏，让画面占满整块屏幕；退出时恢复 —— 与改前隐藏页签同一条理由。
    internal lateinit var topBar: View
    internal lateinit var bottomNav: View
    internal lateinit var statusBar: View
    internal lateinit var topBarTitle: TextView
    internal lateinit var navItems: LinkedHashMap<AppShell.Page, LinearLayout>
    internal lateinit var navIcons: LinkedHashMap<AppShell.Page, ImageView>
    internal lateinit var statusLeft: TextView
    internal lateinit var statusMiddle: TextView
    internal lateinit var statusRight: TextView
    internal lateinit var pageHost: FrameLayout

    internal lateinit var pageRole: View
    internal lateinit var pageController: View
    internal lateinit var pageControlled: View
    internal lateinit var pageSettings: View
    internal lateinit var pageLog: View
    internal var currentPage = AppShell.Page.ROLE

    /** 设计令牌的唯一入口：颜色/尺寸/字号都从这里取，页面里不写十六进制。 */
    internal val ui by lazy { Ui(this) }

    /// 画面几何（宽高比 + 本地缩放）：视频视图与输入面共用这一份状态。
    internal val viewport = RemoteViewport()

    /// 单指位移 → 远端输入帧的换算（含亚像素误差扩散）。纯 Kotlin，单测覆盖。
    internal val planner = PointerMotionPlanner()

    /// 解码器上报的真实画面尺寸；null 表示还没收到（此时按 16:9 摆放）。
    internal var remoteVideoSize: VideoSize? = null
    // ---- 可视区上报（schema_rev 22）----
    // 上报的是「整块桌面 + 本机设备上这块桌面该占多少像素」，被控端据此决定输出宽度。
    /**
     * 上报去重：同一份几何只登记一次（布局 pass 不是"几何变了"的信号，见 [requestViewportReport]）。
     *
     * 这里**没有时间窗**：所有触发点（手势结束 / 转屏 / 窗口尺寸 / 双击缩放 / 会话建立）
     * 都是离散事件，没有任何一条按帧调用它。旧实现的尾沿防抖 300ms 因此不是「合并抖动」，
     * 而是纯粹延迟 —— 每次手势结束都白等 300ms 才去换清晰度（2026-12-02 用户原话
     * 「有明显延迟，不丝滑」）。同一帧内的重复触发由 [viewportReportRunnable] 去重。
     */
    internal val viewportReportGate = ViewportReportGate()
    internal val viewportHandler = Handler(Looper.getMainLooper())
    internal var viewportReportRunnable: Runnable? = null

    // ---- 流畅性取证（`smooth_out` 一行一条手势）----
    //
    // 用户的原话是「有明显延迟，不丝滑」。这句话拆成可测量的四段，全部用同一个时钟
    // （SystemClock.uptimeMillis，与手势事件同一基准）：
    //   release → report  上报真正发出（旧实现这里固定多出 300ms）
    //   release → ack     被控端回话（裁剪算好、IDR 已请求）
    //   release → frame   与新几何配对的**首帧上屏**（用户看到的「变清晰/换区」）
    //   local_frames      拖动/捏合期间本地画面重排了几次（L1 是否在跟手）
    internal var gestureReleaseMs = -1L

    internal var gestureReportMs = -1L
    internal var gestureAckMs = -1L
    internal var gestureFirstFrameMs = -1L
    internal var gestureRole = "none"
    internal var gestureLocalUpdates = 0
    internal var gestureActive = false
    internal var gestureStartMs = 0L
    internal var gestureProbeFrames = 0
    internal var gestureUiFrames = 0

    /**
     * 手势期间的渲染节拍计数（本端 UI 线程每画一帧 +1）。
     *
     * 为什么用它而不是「按调用次数推」：用户说的「丝滑」就是屏幕上每秒真的换了多少张画。
     * 只数业务回调会把「回调跑了但没合成」也算成流畅，而那种情况下用户看到的还是卡。
     */
    internal val frameProbe = object : Choreographer.FrameCallback {
        override fun doFrame(frameTimeNanos: Long) {
            if (!gestureActive) return
            ++gestureProbeFrames
            Choreographer.getInstance().postFrameCallback(this)
        }
    }

    /** 最近一次 ack 的一句话说明（面板上直接显示，见 [refreshGeometry]）。 */
    internal var lastAckText: String = "未上报"

    /** ack 声明的桌面尺寸：只用于读数里与帧反推值对照（谎报时现场能一眼看出来）。 */
    internal var lastAckDesktop: Pair<Int, Int>? = null

    internal var inputPad: InputPadView? = null

    /// 被控端屏表（lookup_reply.device.displays）。空 = 旧 host 未上报 = 单屏：
    /// 界面**不给**选择入口，行为与多屏支持之前逐字节一致。
    internal var displays: List<RemoteDisplay> = emptyList()

    /// 当前选中的目标屏（0 = 主屏）。只有在 [displays] 多于一块时才可能非 0。
    internal var selectedDisplayId: Int = 0

    /// 屏选择器整行（含标签）；单屏时整行 GONE，不占高度。
    internal var displayRow: LinearLayout? = null
    internal var displayChipRow: LinearLayout? = null
    internal val displayChips: MutableMap<Int, Button> = mutableMapOf()

    /// 鼠标按键锁存（左/中/右，同一时刻只锁一个）。
    ///
    /// 单击/长按只能表达「按一下左键」「按住右键」，而**移动窗口、拖选文本、拖文件**
    /// 都必须「按住左键再移动」，3D 视图旋转/画布拖拽则要「按住中键再移动」；
    /// 单指拖动在这套手势里被刻意定义为「只移动光标」。所以另给显式的锁存开关，
    /// 而不是改拖动语义（改了会让日常移动光标变成拖拽）。
    ///
    /// **唯一真相**：工具条上的锁存键与浮动面板上的三颗按钮都读这一份，
    /// 不存在「面板说按住、工具条说松开」的可能（见 ButtonLatch / MouseButtons）。
    internal val mouseButtons = ButtonLatch()

    /// 最近一次上报给远端的归一化坐标。锁存左键时就按这个点按下，避免「按下」与「光标所在处」不一致。
    internal var lastPoint = NormalizedPoint(5000, 5000)

    // ---- 系统输入法避让（NYCD-481，见 MainActivityIme.kt）----
    /// 当前生效的 IME 高度（px，动画中为插值；0 = 键盘收起）。
    internal var imeHeightPx: Int = 0
    /// insets 报告的最终 IME 高度（动画结束落定用）。
    internal var imeTargetHeightPx: Int = 0
    /// 键盘 insets 动画是否在跑（动画期间由逐帧回调驱动，insets 回调只记目标）。
    internal var imeAnimating: Boolean = false
    /// IME 监听是否已安装（wireEvents 调一次）。
    internal var imeWatcherInstalled: Boolean = false
    /// 键盘避让的关注点（远端归一化纵坐标 0..1）：最后一次点击/远端光标，缺省 0.5 视口中心。
    internal var keyboardFocusV: Double = 0.5
    /// 最近一条 ime_lift 日志（去重）。
    internal var loggedImeLift: String = ""

    /// 浮动鼠标控制器（画成一只小鼠标）：三颗锁存键 + 中缝滚轮的 ▲/▼ + 全部释放。
    /// 位置与展开态与工具条同一套归一化存储。
    internal var mousePanel: MousePanelView? = null
    /// 面板中缝箭头用的滚轮发送器：与手势滚轮是**同一个** handler（同一条 sendWheel、同一份日志）。
    internal val verticalWheel: (delta: Int, x: Int, y: Int) -> Unit by lazy { wheelHandler(horizontal = false) }
    internal var panelAnchor: ToolbarAnchor = PANEL_ANCHOR_DEFAULT
    internal var panelDragging = false
    internal var panelWidth = 0
    internal var panelHeight = 0

    /// 键盘面板的位置（归一化位置，跨会话记住）。默认底部居中、躲开底栏。
    internal var keyboardAnchor: ToolbarAnchor = KeyboardShelf.DEFAULT

    /// 键盘面板与 Activity 之间的接线：只做「把一块文本真的写进 socket」，其余在面板里。
    internal val keyboardHost = object : KeyboardPanelView.Host {
        override fun onDeliverChunk(chunk: KeyboardComposer.Chunk) {
            deliverKeyboardChunk(session, chunk)
        }

        override fun onActionKey(key: KeyboardPad.Key) {
            if (key.toggle) toggleModifierKey(key) else sendSpecialKey(key)
        }

        override fun onToggleKey(key: KeyboardPad.Key) {
            toggleModifierKey(key)
        }

        override fun onDirectMode(enabled: Boolean) {
            if (enabled) enterDirectMode("panel_toggle") else exitDirectMode("panel_toggle")
        }


        override fun onClose() {
            applyOverlay(SessionOverlay.NONE, "close_keyboard")
        }

        override fun onResetPosition() {
            keyboardAnchor = KeyboardShelf.DEFAULT
            persistKeyboardAnchor()
            placeKeyboardPanel()
            Log.i(
                "NYCDESK",
                "keyboard_panel reset anchor=" + keyboardAnchor.xFraction + "," + keyboardAnchor.yFraction,
            )
        }

        override fun onDragged(left: Int, top: Int) {
            val panel = keyboardPanel ?: return
            if (!::stage.isInitialized) return
            keyboardAnchor = KeyboardShelf.normalize(
                left,
                top,
                KeyboardShelf.Box(panel.width, panel.height),
                keyboardArea(),
                keyboardAnchor,
            )
            persistKeyboardAnchor()
            Log.i(
                "NYCDESK",
                "keyboard_panel rect=" + left + "," + top + "," + panel.width + "x" + panel.height +
                    " anchor=" + keyboardAnchor.xFraction + "," + keyboardAnchor.yFraction,
            )
        }
    }

    /// 输入语义（绝对定位 / 相对位移）。
    ///
    /// 默认**绝对定位**：画面与输入面合成一块之后，用户对「一块屏」的直觉是
    /// 「手指落在画面上的哪一点，光标就去哪一点」——相对语义需要用户先学会「像触控板一样蹭」，
    /// 不该是默认。
    ///
    /// 相对语义保留为精修档：手机屏只有几英寸，要把 1920/4K 桌面上的小目标点准，
    /// 只有相对位移能靠「多次短扫」慢慢逼近。切换见 [applyInputMode]。
    internal var inputMode: PointerMotionPlanner.Mode = PointerMotionPlanner.Mode.Absolute

    /// 粘滞锁存的修饰键（Ctrl/Alt）。软键盘输入与特殊键共用这一份状态，不各算各的，
    /// 否则一边锁着 Ctrl、另一边按掩码 0 发键，远端会把 Ctrl 掐掉。
    internal val modifierState = ModifierState()

    // 真实连接句柄（后台线程创建，UI 线程持有）
    internal var signaling: SignalingClient? = null

    /** 本次会话的设备身份说明（指纹前 8 字节 / 未就位 / 未注册），由连接线程写入。 */
    internal var identityLabel: String = ""

    /**
     * 会话通道实际走上的传输方式（由 [connectSessionChannel] 写）。
     *
     * 界面读它而不是读 `SessionClient` 的字段：没有 session_pins 时根本不会建 TLS，
     * 那时也要能如实显示"明文"而不是留空让人猜。
     */
    internal var sessionTransportLabel: String = ""

    /**
     * 这条会话实际走上的路由（分流 / 直连 / 中继 / 未设标识），由 [connectSessionChannel] 写。
     *
     * 与 [sessionTransportLabel] 分开：那行是给人看的整句，这里面是**一种状态**，
     * 信息面板与状态条要按同一种状态各自拼句子，不能各判一次（判错一次就多一处谎）。
     */
    internal var sessionRouteKind: SessionRouteKind = SessionRouteKind.NO_META

    /**
     * 本次会话实际连的目标（直连候选 `addr:port`，或 `中继 addr:port（中继）`）。
     *
     * 单独一个字段而不是在状态条里现拼 [Candidate]：走中继时候选地址**不是**连上的地址，
     * 状态条上写候选就是在撒谎，而用户排查"为什么这么慢"时第一眼看的就是这一行。
     */
    internal var sessionChannelTarget: String = ""

    /**
     * 选路那一步的事实（例如「直连 192.168.110.228:7812 不通 → 中继」）；null = 没发生回落。
     *
     * 与 [sessionRouteKind] 分开：路由说"现在走的是中继"，这条说"为什么不是直连"。
     * 只报前者的时候，用户没法判断是该去查网络还是查配置（NYCD-157 现场就是这样：
     * 面板只写「中继」，而探测明明说过同网段可直连）。
     */
    internal var sessionPathNote: String? = null

    /**
     * 本进程里第几次真实连接（0 = 首次）。
     *
     * 用途只有一个：换网/掉线之后的重连，面板必须说清这次走的是**打洞/中继/直连**哪一条、
     * 为什么（[ReconnectPath]）。重连时的 STUN 与打洞**一律重新来一遍** —— NAT 映射换了，
     * 沿用旧映射等于打一个已经不存在的洞。
     */
    internal var realConnectAttempts = 0

    /**
     * 打洞那一条腿的事实（NYCD-158）：成功是 `path=udp_punched rtt=…`，失败是
     * `path=udp_fallback stage=… reason=…`。null = 这次没试打洞。
     *
     * 为什么原样保留整行而不是自己拼一句话：那一行里的 stage/reason 是**稳定词**，
     * 用户截图给我就能直接判断该做什么（开服务器 UDP 端口 / 只能走中继 / TLS 没握上）。
     */
    internal var sessionUdpLine: String? = null

    /**
     * 会话页必须**持续可见**的未加密标识；null = 这条会话是加密的（没有要提醒的）。
     *
     * 单独一个字段而不是从 [sessionTransportLabel] 里现推：状态条那行会被后续的统计文案
     * 整行覆盖，靠它兜底的提醒等于没有。
     */
    internal var sessionBadge: String? = null
    internal var session: SessionClient? = null

    /**
     * 本地合成光标（schema_rev 26，NYCD-201）。
     *
     * 为什么光标要由主控端自己画：指针原先只以视频像素存在，视频一旦掉到 3 fps（弱网、
     * 大关键帧）指针就跟着冻住 —— 而输入链其实是通的。现在被控端把「位置/可见性/形状」
     * 单独发过来（≤60 Hz、40–80 B），本端按帧时间戳对齐后自己合成，指针与画面帧率解耦。
     */
    internal val cursorChannel = CursorChannel()

    /// 叠在视频面上的光标层（不吃触摸，见 [CursorOverlayView]）。
    internal lateinit var cursorOverlay: CursorOverlayView

    /// 上一次打 `cursor_rx` 读数的时刻（每秒一行；只在收到过光标消息时打，不刷屏）。
    internal var cursorLogAtMs: Long = 0L

    /** 当前**已上屏**那一帧的 pts（解码器报告，微秒）；还没有帧时为 -1。 */
    @Volatile
    internal var lastPresentedPtsUs: Long = -1L

    /**
     * 光标等上屏帧 pts 的 50ms 兜底（见 [CursorChannel.ptsWaitRemainingMs]）。
     * 由 [scheduleCursorWaitTimeout] 在主线程 postDelayed；到期用同一 presented 水位复查
     * （[CursorChannel.onFramePresented] 无参）把最新 pending 画出来，低帧率下光标不再被
     * 整段帧间隔压住（取舍：指针最多领先当前画面 50ms）。
     */
    internal val cursorTimeoutRunnable: Runnable = object : Runnable {
        override fun run() {
            val remaining = cursorChannel.ptsWaitRemainingMs
            if (remaining != null && remaining > 0L) {
                // Handler 与 nanoTime 毫秒取整可能差 1ms：没到期就按剩余时间再排一次。
                viewportHandler.postDelayed(this, remaining + 1L)
                return
            }
            if (cursorChannel.onFramePresented() && isCursorOverlayInitialized()) {
                cursorOverlay.show(cursorChannel.placement())
            }
        }
    }

    /**
     * 被控端的「视频几何版本」（最近一条 cursor 的 transform_version）。
     *
     * 它由被控端在解码尺寸/缩放/换屏/DPI 变化时 +1，客户端用它丢弃旧几何下算出来的坐标。
     * 本端只记录"当前这一帧属于哪一版"——一帧上屏时若手里有更新版本的光标，就采纳新版本
     * （见 [CursorChannel.onFramePresented]）；版本号本身不是本端算出来的东西。
     */
    internal var cursorTransformVersion: Long = 0L
    internal var echoThread: Thread? = null
    /**
     * 画面接收路径：Surface → 解码器 → 帧 → 首帧（见 [VideoReceivePath]）。
     *
     * 为什么不让 Activity 自己攥着解码器：SurfaceView 的 surface 会被系统销毁重建
     * （锁屏、切后台、旋转、分屏），而 MediaCodec 把 surface 记在 configure 那一刻 ——
     * surface 失效它不报错，只把帧渲染到没人显示的地方。谁该建、谁该拆、拆完谁负责让
     * 新解码器自己出画面，都在 [VideoReceivePath] 里（那里有 JVM 用例逐毫秒驱动）。
     */
    internal val videoPath = VideoReceivePath<VideoDecoder>(
        open = { surface, sets -> newVideoDecoder(surface as android.view.Surface, sets) },
        close = { decoder -> decoder.close() },
        requestIdr = { reason ->
            Log.i(TAG, "idr_request reason=$reason")
            // 新解码器起解前没有任何参考帧，这一条走会话层限频（[KeyframeResync]）：
            // 一连串 surface 重建不许把上行灌满。首帧兜底的节拍由 [FirstFrameWatchdog]
            // 自己管（1s→2s→4s→8s→10s），不再叠一层，所以那一条直接发。
            if (reason == VideoReceivePath.REASON_FIRST_FRAME_TIMEOUT) {
                requestKeyframe()
            } else {
                session?.onDecoderWaitingForIdr()
            }
        },
    )
    internal var firstFrameRendered = false

    /// 解码器最近一次 `onError` 的原文；null = 没报过错。
    /// 为什么要留着：用户看不到 logcat，而「解码器为什么没起来」只有这句话能回答。
    /// 首帧前它显示在 PARTIAL 占位里，上屏后随占位一起隐藏。
    internal var decoderErrorText: String? = null

    /// PARTIAL 占位文案的刷新节拍：**1 秒一次**，不跟帧走。
    ///
    /// 不按帧刷的理由：帧率未知（远端可能 5fps 也可能 60fps），按帧刷会把 UI 线程拖进
    /// 无谓的布局；更要紧的是帧**不来**时按帧刷就永远不更新，而那正是最需要读数的时候。
    internal val videoDiagHandler = Handler(Looper.getMainLooper())

    internal val videoDiagTick = object : Runnable {
        override fun run() {
            updateVideoPlaceholder()
            refreshAudioRate()
            watchFirstFrame()
            // 摄像头那一路的节拍不在这里：画布在控制页，而这一拍只在画面页跑
            // （所以 2026-12-14 停在控制页时，「没有画面」一行日志都没有）。见 [cameraWatchTick]。
            applyMediaUi()
            if (connected) videoDiagHandler.postDelayed(this, VIDEO_DIAG_TICK_MS)
        }
    }

    /// 上一次 1 秒节拍看到的摄像头完整帧数（差值 = 帧率，只在 [cameraWatchTick] 里读写）。
    internal var lastCameraFrames: Long = 0

    /**
     * 摄像头首帧的等待上限：`Streaming` 只说明被控端答应了，帧到没到是另一件事。
     * 4 秒 = 一个 GOP（摄像头编码器 keyframe_interval=30 @15fps）+ 建解码器的时间。
     */
    internal val CAMERA_FIRST_FRAME_MS = 4000L

    /**
     * 会话生命周期状态机：切后台要不要保活、回来该重绘还是报断开、断线后界面显示什么。
     *
     * 纯 Kotlin（[com.nycdesk.app.session.state.SessionLifecycle]），JVM 单测覆盖；这里只按它返回的
     * 动作去碰 Service / 界面。把判断抽出去的理由见那个类：Android 12+ 从后台起前台服务
     * 会被直接拒绝，所以「什么时候起服务」必须精确到 Activity 还可见的那一刻。
     */
    internal val lifecycle = SessionLifecycle()

    /// 本次会话的「host:port」，只用于保活通知的副标题（用户下拉通知要能认出是哪一台）。
    internal var sessionEndpoint: String = ""

    /**
     * 这次连接期间 App 退到过后台吗（COL-259）。
     *
     * 它是失败文案里唯一能区分「本端被系统挂起」与「对端没回应」的事实：两者的下一步
     * 完全相反（等在前台重试 vs 去查被控端）。只在这一刻成立，所以每次连接开始时清零。
     */
    internal var connectWentBackground = false
    /** 这次运行里是否真的连上过（决定回前台要不要自动重连）。 */
    internal var hadSession = false
    /** 用户主动断开（点「断开」/通知栏断开）：置位后不再自动重连。 */
    internal var userClosedSession = false
    /** 自动重连的退避与去重（收到帧就归零）。 */
    internal val reconnectPolicy = AutoReconnectPolicy(AUTO_RECONNECT_MAX, RECONNECT_DEDUP_MS)
    internal val main = android.os.Handler(android.os.Looper.getMainLooper())

    /// 断线浮层：会话死了但界面还停在会话页时，用它明确告诉用户发生了什么、下一步做什么。
    internal lateinit var droppedOverlay: View
    internal lateinit var droppedTitle: TextView
    internal lateinit var droppedReason: TextView
    internal lateinit var droppedGuidance: TextView

    // 触摸回调在 UI 线程触发，socket 写必须切后台线程（否则 NetworkOnMainThreadException）。
    // 单线程保证输入帧顺序与 seq 一致。
    internal val inputExecutor: ExecutorService = Executors.newSingleThreadExecutor { r ->
        Thread(r, "nycdesk-input-send").apply { isDaemon = true }
    }

    internal var busy = false
    internal var connected = false
    private var autoConnect = false

    /// 当前生效的端点（内置默认 / 本地 endpoint.json / 用户填写）。
    internal var endpoint: EndpointConfig.Resolved? = null

    /// 本次生效的服务端身份（来自验签通过的 manifest 或显式 devtrust）。null = 没有可信身份。
    internal var trust: ManifestTrust.Resolved? = null

    /// 配置层（内置默认或 endpoint.json）给出的地址。身份（pin）只在配置层描述的就是**这个地址**时
    /// 才跟着它走（见 [configuredSessionPins]）。
    internal var configLayerAddr: String? = null

    /// 上次解析/持久化时的端点地址（host:port）。换被控端就是它变了——会话 pin 跟着端点走，
    /// 变了就必须清掉旧 pin，否则用户会看到一条他无法理解的 TLS_PIN_MISMATCH。
    internal var lastEndpointAddr: String? = null

    /// 当前输入框里的会话 pin 是否是**自动填进去的**（预填/配置层）。只有自动填的值才会在
    /// 换端点时被清掉；用户当场手敲的新 pin 不动——他刚刚才为这台机器敲进去。
    internal var autoSessionPin: String? = null

    /// 本次连接允许使用的配置层会话 pin（只在「当前地址就是配置层地址」时非空）。
    internal var sessionPinsForConnect: List<String> = emptyList()

    /** 本次连接尝试用的配对码：只在会话建立（enterRealSession）后才落盘为「上次成功的码」（CON-05）。 */
    internal var lastAttemptedPairCode: String? = null

    // 可选 SRP 配对码：仅在被控端开启 --require-code 时提供；走信令的默认路径留空（配对码只做 lookup）。
    // 这是 native/client/main.cpp:536-539 的口径——信令路径与直连 SRP 路径互斥。
    internal var srpCode: String? = null

    // R-16 第 3 步：两张连接目标列表（状态 + 落盘 + intent 预填）搬进 `connect/ConnectFormController`。
    // 宿主回调同样用匿名对象转发（理由同前两步：不改类声明，detekt 基线签名才不会被记成"新告警"）。
    private val connectFormUi: ConnectFormUi = object : ConnectFormUi {
        override fun onServerBookChanged() {
            renderServerRow()
            // 被控端正在监听时换了服务器：注册对象要跟着换（syncHostRegistration 在 renderControlled 里）。
            if (::controlledStartButton.isInitialized) renderControlled()
        }
        override fun onDirectBookChanged() {
            renderDirectTargetRow()
        }
        override fun applyPrefill(prefill: ConnectPrefill) {
            prefill.connectText?.let { connectStringInput.setText(it) }
            prefill.sessionPin?.let { sessionPinInput.setText(it) }
            if (prefill.modeDirect) switchMode(ConnectScreen.Mode.DIRECT)
            prefill.directCode?.let { directCodeInput.setText(it) }
            autoConnect = prefill.autoConnect
            prefill.srpCode?.let { srpCode = it }
            if (prefill.diagGesture) {
                // 手势叠加层只给自动化/排查用；顶部那条信息条的开关是按钮的事，这里不动它。
                inputPad?.showGestureDiag = true
            }
        }
        override fun defaultPort(): Int = loadDefaultPort()
        override fun note(text: String) {
            this@MainActivity.note(text)
        }
        override fun directPinAddresses(): List<String> = directPins.addresses()
    }

    internal val connectForm: ConnectFormController by lazy {
        ConnectFormController(connectFormUi, getSharedPreferences(PREFS_NAME, MODE_PRIVATE))
    }

    /// 保存的服务器列表 + 上次选中的那台（方案 §P0「服务器列表 + 首次引导」）。
    internal val serverBook: ServerBook.Book get() = connectForm.serverBook

    /// 直连目标列表 + 上次选中的那台（JSON；[DirectTargetBook] 是格式的唯一权威）。
    internal val directBook: DirectTargetBook.Book get() = connectForm.directBook

    /// 连接历史（最多 50 条、最新在前；[ConnectionHistory] 是格式的唯一权威）。
    internal var connectionHistory: List<ConnectionHistory.Entry> = emptyList()

    /// 被用户「删除」（忽略）掉的建议值地址：端点配置还给出它，但用户不想再看到它。
    internal var ignoredSuggestedAddr: String? = null

    /// 上一次渲染出来的下拉结论：点击回调按它执行（避免点一下就把模型重算一遍）。
    internal var serverDropdownModel: ServerListModel.Dropdown? = null
    internal var directDropdownModel: DirectTargetListModel.Model? = null

    /// 本机记下的服务器身份（TOFU）。键是 `host:port`，值是第一次见到的 SPKI 指纹。
    ///
    /// 列表里的 pin 是**配置的身份**；这一份是「第一次连上时见到的身份」。两者分开：
    /// 前者由用户/运维给出（选中一台没有它的服务器会被拒绝），后者只用于「这台是不是换了身份」
    /// 的提示，并会在握手验过之后写回列表那一条（见 [recordTofu]）。
    internal var tofu: Map<String, TofuStore.Record> = emptyMap()

    /** 信任库损坏时 fail closed；只有用户明确清除并重置后才能重新建立 TOFU。 */
    internal var tofuStoreCorrupted: Boolean = false

    /// 最近一次连接的身份判定与它的地址：失败文案要说清「这次用的是什么身份」，而不只是「pin 不匹配」。
    internal var lastIdentity: ServerIdentity.Decision? = null
    internal var lastIdentityAddr: String? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        // 方向偏好刻意**不**从上次退出时读回：用户在会话里按「旋转」按出来的横屏是临时视图，
        // 不是要带到下次的偏好（COL-247）。启动那一刻的方向由 snapLaunchToPortrait 保证。
        // 被控端引擎必须在建页之前就位：被控页要显示证书指纹，而指纹是异步读 Keystore 的。
        hostEngine = HostEngine.get(this)
        // 帧源工厂跟着进程级引擎活，所以用 applicationContext：钉住 Activity 会漏一整个界面。
        // 授权结果 → MediaProjection 的那一跳在 192 的 AndroidHostFrames 里。
        hostEngine.frames = AndroidHostFrames(applicationContext)
        // 注入后端（NYCD-193）：服务没开时它自己拒绝每一次注入并给出可显示的原因，
        // 引擎默认的 UnavailableInputSink 只是 193 落地前的占位。
        hostEngine.inputSink = AccessibilityInputSink()
        hostRegistration.attach { state ->
            // 回调在注册线程；界面只在主线程改。
            runOnUiThread {
                hostRegistrationState = state
                renderControlled()
            }
        }
        hostEngine.onChanged = {
            // 被控状态有两处要刷：被控页正文（按钮/原因/捕获范围）与底部状态条的「被控」段。
            // 只刷前者会让状态条停在「未开启」，只刷后者会让页面按钮还是「允许被控」。
            if (::controlledStartButton.isInitialized) {
                renderControlled()
                renderStatus()
            }
        }
        setContentView(buildRoot())
        // 先回填用户上次手填的会话 pin，再解析端点：顺序反了会让配置层的值覆盖掉手填值。
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
            .getString(KEY_SESSION_PIN, null)
            ?.takeIf { it.isNotBlank() }
            ?.let {
                sessionPinInput.setText(it)
                autoSessionPin = it.trim()
            }
        loadEndpoint()
        // 服务器列表必须在端点解析之后读：端点配置给的是**建议值**，保存的选择才是「上次用的那台」。
        loadIgnoredSuggestion()
        connectForm.loadServerBook()
        loadTofu()
        connectForm.loadDirectBook()
        // 配对码按端点留存（457 一轮反馈）：启动/重建都把选中端点的留存码预填（没存过是空框）。
        if (::directCodeInput.isInitialized) directCodeInput.setText(directCodeStore.get(connectForm.directBook.selected ?: ""))
        loadConnectionHistory()
        // 意图预填只在**首次创建**时生效。Activity 被系统重建（旋转、深色模式、后台被回收后
        // 回来）时 intent 还是启动那一份，再预填一次会把用户刚切到的模式按回启动时的样子 ——
        // 2026-12-22 现场：用 `--es mode direct` 起的 App，切回信令后一重建又跳回直连，
        // 用户看到的是「点标签没反应」。重建要恢复的是**用户当前的选择**，不是 intent。
        // 同一条也管住 `autoConnect`：不预填就不会在重建时再发起一次连接。
        if (savedInstanceState == null) {
            connectForm.prefillFromIntent(intent)
        } else {
            selectedMode = ConnectScreen.modeFrom(savedInstanceState.getString(STATE_MODE), selectedMode)
            controlledMode =
                ConnectScreen.modeFrom(savedInstanceState.getString(STATE_CONTROLLED_MODE), controlledMode)
        }
        // 信令页上次成功用的配对码（CON-05）：退出重进后预填，连接不再要求重新配对。
        // intent 预填优先（自动化入口不被盖掉）；宿主改过码时预填会得到「配对码没对上」，
        // 重输即更新。
        if (connectStringInput.text.isNullOrBlank()) {
            getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
                .getString(KEY_LAST_PAIR_CODE, null)
                ?.takeIf { it.isNotBlank() }
                ?.let { connectStringInput.setText(it) }
        }
        wireEvents()
        renderState()
        loadDeviceIdentity()
        loadLocalAddresses()
        installBackHandler()
        note("界面就绪（版本 " + appVersion + "）")
        // intent 里说「连上就开会话」：直接落到主控页，不让用户再点一次导航。
        if (autoConnect) showPage(AppShell.Page.CONTROLLER)
        // 首帧之前也要按 16:9 摆好画面（否则会先按 MATCH_PARENT 拉伸一帧再跳）。
        refreshGeometry()
        // 规则本身从「自动」起步（UNSPECIFIED），再单独把启动这一刻扳成竖屏。
        applyOrientation(orientationState)
        snapLaunchToPortrait()
        if (autoConnect) attemptConnect(simulated = false)
    }

    /**
     * 重建时保住用户当前选的连接方式。
     *
     * 不存的话 `selectedMode` 会退回字段默认值（信令），于是「直连模式下旋转一下」就变成信令 ——
     * 与 intent 预填那条是同一个病：**重建不该改变用户的选择**。
     */
    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        outState.putString(STATE_MODE, selectedMode.name)
        outState.putString(STATE_CONTROLLED_MODE, controlledMode.name)
    }

    /**
     * 退到后台：远端不能还留着一个按着的键（COL-86）。
     *
     * 切后台是个典型的中断口：用户按下某个键、App 被切走，那条 up 就再也没有人发。
     * 这里不判断「是不是正在打字」—— 一次多余的 release_all 代价是一次空注入，
     * 漏掉一次的代价是用户桌面一直被那个字符刷屏。
     */
    override fun onPause() {
        releaseAllKeys("activity_pause")
        super.onPause()
    }

    internal lateinit var connectStringInput: EditText
    internal lateinit var inputHint: TextView
    internal lateinit var serverNotice: TextView
    /** 被控端那一页上的同一行：它读的是**同一份**列表结论（[renderServerRow]）。 */
    internal lateinit var controlledServerDropdown: DropdownPicker

    // ---- ycdesk 页面（规格 §4）用到的控件与状态 ----
    internal lateinit var localNetworkText: TextView
    internal lateinit var controlledSegmented: Ui.Segmented
    internal lateinit var controlledNotice: TextView
    internal lateinit var controlledLampDot: View
    internal lateinit var controlledLampLabel: TextView
    /** 红灯旁那一行启动失败原因（单行，超出省略）；非失败态 GONE。 */
    internal lateinit var controlledLampReason: TextView
    internal lateinit var controlledDirectGroup: LinearLayout
    internal lateinit var controlledSignalingGroup: LinearLayout
    internal lateinit var controlledRegistrationLine: TextView
    internal lateinit var controlledStartButton: TextView
    internal lateinit var controlledPortInput: EditText
    internal lateinit var controlledPairCodeInput: EditText
    internal lateinit var controlledFingerprint: TextView
    internal lateinit var controlledSessionHint: TextView
    /** 通知权限被拒时的唯一出路：直接打开本应用的通知设置页。 */
    internal lateinit var controlledNotificationAction: TextView

    /** 被控端的进程级编排（Keystore 身份、前台服务、会话、状态机）。 */
    internal lateinit var hostEngine: HostEngine
    /** 被控端到信令服务器的注册（NYCD-193）；只在 SIGNALING 模式与会话监听期间运行。 */
    internal val hostRegistration = HostRegistration()
    internal var hostRegistrationState: HostRegistration.State = HostRegistration.State.Idle
    /** 当前这次注册的输入摘要（服务器|端口|配对码）：同一组参数不重复 start。 */
    internal var hostRegistrationKey: String? = null
    /** 等 MediaProjection 系统对话框返回后要继续的启动参数（端口 + 配对码）。 */
    internal var pendingHostStart: Pair<Int, String>? = null
    /** 这次授权请求的范围：没有会话时为 null（被控页据此决定写不写「捕获范围」）。 */
    internal var captureScope: CaptureScope? = null
    /** 上一次渲染的被控状态：用来在"断开 → 空闲"那一刻换一个配对码。 */
    internal var renderedHostState: HostUiController.State? = null
    /** 程序写配对码（换码/锁定）时置位：那不是用户编辑，不许清掉刚留下的失败原因。 */
    internal var suppressControlledEditClear: Boolean = false
    internal lateinit var serverDropdown: DropdownPicker
    /** 设置页「设备信息」卡：设备 ID / 指纹两行可复制 + 一行身份状态。 */
    internal lateinit var settingsDeviceIdRow: Ui.RowView
    internal lateinit var settingsFingerprintRow: Ui.RowView
    internal lateinit var settingsIdentityStatus: TextView
    /** 主控页的连接历史：行列表 + 空态文字（清空按钮由模型给可用性）。 */
    internal lateinit var connectionHistoryBox: LinearLayout
    internal lateinit var connectionHistoryEmpty: TextView
    internal lateinit var connectionClearAction: TextView

    /** 本机设备身份（异步读取；[deviceIdentityReason] 在不可用时给一句人话）。 */
    internal var deviceIdentity: DeviceIdentity? = null
    internal var deviceIdentityReason: String = "读取中…"

    /** 连接日志：顶栏「日志」页与连接页的日志盒共用这一份（规格 §3 `log-box`）。 */
    internal val connectLog = ConnectLog()
    internal val logBoxes = ArrayList<Ui.LogBox>()
    internal lateinit var fullLogText: TextView

    /** 设置页每一行的"当前值"视图；刷新只从这里落字（见 [refreshSettings]）。 */
    internal lateinit var settingsValues: MutableMap<String, TextView>
    internal lateinit var settingsWheelLabel: TextView
    internal var settingsWheelBar: SeekBar? = null

    /** 版本号来自构建（gradle 从仓库根 VERSION 推导），状态条右侧就是它。 */
    internal val appVersion: String by lazy {
        try {
            packageManager.getPackageInfo(packageName, 0).versionName ?: "—"
        } catch (e: Exception) {
            "—"
        }
    }

    /**
     * 刷新详情抽屉里的读数。**不跟帧走**是刻意的 —— 没帧的时候（黑屏、卡死、断流）
     * 恰恰是最需要看读数的时候，而「跟帧刷新」在那时一行都不会更新，看起来像界面死了。
     */
    internal val infoTickTask = object : Runnable {
        override fun run() {
            if (infoText == null) return
            refreshInfoPanel()
            infoTicker.postDelayed(this, INFO_REFRESH_MS)
        }
    }

    // 文件传输面板（NYCD-141）的接线在 files/FilePaneController.kt：这里只剩 SAF 回调的转发。
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode == REQ_MEDIA_PROJECTION) {
            val pending = pendingHostStart
            pendingHostStart = null
            if (!hostEngine.onProjectionResult(resultCode, data)) {
                captureScope = null
                note("被控：没有获得屏幕录制授权，未启动")
                return
            }
            if (pending != null) {
                hostEngine.start(
                    pending.first,
                    pending.second,
                    hostMediaCameraAllowed(),
                    hostMediaMicAllowed(),
                    // 本版未交付：被控端麦克风/摄像头链路未接线，能力位恒 false（如实上报，不要改成 true）。
                    cameraSupported = AndroidFrameSource.CAMERA_SUPPORTED,
                    audioSupported = AndroidFrameSource.AUDIO_SUPPORTED,
                )
            }
            return
        }
        if (requestCode == FileManagerPageController.REQ_PICK_TREE) {
            if (resultCode == RESULT_OK) data?.data?.let { fmOnSafTreePicked(fileManagerPage, this, it) }
            return
        }
        if (requestCode != FilePaneController.REQ_PICK_FILE) return
        val uri = data?.data
        if (resultCode != RESULT_OK || uri == null) return
        filePane.startSend(uri)
    }

    override fun onResume() {
        super.onResume()
        // 从系统授权页回来（或存储状态变化）后重算位置表：读不到的那几条当场变成可进入。
        fileManagerPage.onRootsChanged()
        recorderHost.renderScreenRecord()
    }

    internal val cameraWatchHandler = Handler(Looper.getMainLooper())

    /**
     * 画布自己的 1 秒节拍：首帧兜底 + 实测帧率。
     *
     * 为什么必须挂在画布这一侧：改前首帧兜底只跑在画面页的每秒节拍里，于是用户停在控制页、
     * 画布黑着的时候，日志里**一行都没有**（2026-12-14 现场：两次 `control_tap=camera`，
     * 没有 `camera_first_frame`，也没有 `camera_no_frame`）。
     */
    internal val cameraWatchTick = object : Runnable {
        override fun run() {
            if (!connected || !mediaSwitches.camera.isOn || cameraFirstFrame) return
            val frames = session?.cameraFrames ?: lastCameraFrames
            mediaSwitches.camera.setRate((frames - lastCameraFrames).toInt().coerceAtLeast(0))
            lastCameraFrames = frames
            if (::cameraTitle.isInitialized) {
                val size = cameraLastSize
                val sizeText = if (size != null) " " + size.width + "×" + size.height else ""
                cameraTitle.text = "摄像头" + sizeText + " · " + mediaSwitches.camera.rate + " 帧/秒"
            }
            // 1 Hz 诊断行：把「帧在不在到、解没解、排了多长、上屏慢不慢」压成一行。
            // 判据见 reports/NYCD-263.md「延迟读数怎么读」：queued 涨 = 解码/上屏跟不上，
            // queued 低而 fps 低 = 编码/网络（宿主那一侧）。
            val decoder = cameraDecoderSlot.current()
            Log.i(
                TAG,
                "camera_stat fps=" + mediaSwitches.camera.rate +
                    " frames=" + frames +
                    " in=" + cameraPlayback.framesIn +
                    " delivered=" + cameraPlayback.framesDelivered +
                    " queued=" + (decoder?.queuedFrames ?: -1) +
                    " latency=" + (decoder?.latencySummary ?: "n/a"),
            )
            watchCameraFirstFrame()
            applyMediaUi()
            cameraWatchHandler.postDelayed(this, CAMERA_WATCH_TICK_MS)
        }
    }

    internal val CAMERA_WATCH_TICK_MS = 1_000L

    private fun wireEvents() {
        // 系统输入法避让（NYCD-481）：读 IME 高度喂给 viewport（键盘弹出上移画面、收起清零）。
        installImeLiftWatcher()
        // 角色卡片与方式按钮的点击监听在创建时各自挂好（它们只改一个值，见 switchMode）。
        listOf(connectStringInput).forEach { field ->
            field.addTextChangedListener(AfterTextChanged {
                errorText.visibility = View.GONE
                renderStatus()
            })
        }

        connectButton.setOnClickListener { attemptConnect(simulated = false) }

        // 输入面：坐标已相对**画面内容矩形**归一化（0..10000），直接构造协议输入帧。
        inputPad?.let { pad ->
            // 画面几何与视频共用一份：输入面据此把归一化基准落在「画面内容矩形」上，
            // 黑边里的点夹到边缘 —— 两端看到的与点到的才是同一块区域。
            pad.viewport = viewport
            pad.showFingerFeedback = true

            pad.onZoom = { focusX, focusY, factor ->
                noteLocalTransform("pinch")
                Log.i("NYCDESK", "gesture_out=zoom factor=$factor")
                val changed = viewport.applyPinch(
                    pad.width.toDouble(), pad.height.toDouble(),
                    focusX.toDouble(), focusY.toDouble(), factor.toDouble(),
                )
                // 几何变了，绝对落点的换算基准也就变了：余量与去重基准必须一起作废。
                if (changed) {
                    planner.reset()
                    refreshGeometry()
                }
            }

            // ① 指尖**位置** → 绝对落点。这是合成一块之后的主路径：
            //    手指落在画面上的哪一点，远端光标就去哪一点；按住左键时它自动变成拖动
            //    （宿主那边按键状态独立维护，光标跟着手走 = 拖着窗口/文件走）。
            //
            //    单指**永远**是光标，放大态也一样：缩放只改 `viewport.fit` 的映射，
            //    落点跟着画面一起放大，手指点哪儿光标就到哪儿。旧实现在放大态把单指滑动
            //    路由成平移视口，一个包都不发 —— 用户的原话是「缩放后不再能跟随」。
            pad.onTrack = { x, y ->
                // 指尖位置是边缘跟随的唯一输入：按住不动时没有新上报，推力就靠这里存下的
                // 最后一处位置在 runnable 里逐帧重算（见 edgePanRunnable 的说明）。
                lastTrackX = x
                lastTrackY = y
                // 边缘跟随是放大态把视口推到边角的补充手段（双指只做本端缩放/平移）；
                // 单指在边缘带里持续顶出去时逐帧推画面，离开带子/抬手即停。
                edgePanPush = edgePushAt(x, y)
                if (edgePanPush.active) scheduleEdgePan()
                if (inputMode == PointerMotionPlanner.Mode.Absolute) {
                    val fit = viewport.fit(pad.width.toDouble(), pad.height.toDouble())
                    val point = planner.absolutePosition(fit, x, y)
                    if (point != null) {
                        lastPoint = point
                        sendAbsolute(point)
                    }
                }
            }

            // ② 手指**位移**：只有相对语义（触摸板）用得上，乘增益换成远端物理像素，
            //    亚像素余量留到下一帧（误差扩散）。
            //
            //    绝对语义下这里什么都不做：位置已经由 ① 逐帧发过了。曾经「直接点击模式」
            //    在这一支写的是 Unit —— 那正是「手指在画面上滑动、远端光标不动」的直接原因。
            pad.onMove = { dx, dy ->
                if (inputMode == PointerMotionPlanner.Mode.Incremental) {
                    val step = planner.relativeStep(dx, dy)
                    if (step.dx != 0 || step.dy != 0) sendRelative(step.dx, step.dy)
                }
            }

            // ③ 双指平移视口：纯本端，一个包都不发。放大后才有效（1x 时
            //    `RemoteViewport.applyPan` 自己返回 false，双指拖动无效果、也不发包）。
            pad.onPan = { dx, dy ->
                val moved = viewport.applyPan(
                    pad.width.toDouble(), pad.height.toDouble(),
                    dx.toDouble(), dy.toDouble(),
                    RemoteViewport.MAX_OVERSCROLL_DP * density,
                )
                // 几何变了，绝对落点的换算基准也就变了：余量与去重基准必须一起作废。
                // 1x 时 applyPan 返回 false（双指拖动无效果），不记本地变换、不发任何包。
                if (moved) {
                    noteLocalTransform("pan")
                    planner.reset()
                    refreshGeometry()
                }
            }

            // 松手才回弹（见 InputPadView.onGestureEnd 的说明）：拖动途中收回和手指抢位移。
            pad.onGestureEnd = {
                edgePanPush = EdgeAutoPan.Push()
                if (viewport.hasOverscroll) scheduleOverscrollSettle()
                // 手势结束 = 几何定下来了：立刻上报（不再有 300ms 静默窗，见 ViewportReportGate）。
                finishGesture()
                requestViewportReport()
            }

            // 双击不再触发本地缩放（2026-12-15 验收判据：双击要打开文件/图标，与缩放互斥；
            // 缩放保留双指捏合与胶囊回 1x）—— 双击的第二下现在照常发按键帧，且带
            // fromDoubleTap 让发送层省掉第二次定位帧（DESK-05）。

            // 鼠标按键：tap→左键，长按→右键。Button 名称来自 InputPadView（协议 MouseButton 口径）。
            //
            // 两种语义的落点口径不同，差别只在这里：
            //   * 绝对：按键帧带上指尖落点（光标此刻就在那儿，帧里的坐标只是复述）；
            //   * 相对：按键帧的坐标是「当前光标位置的复述」，绝不塞指尖坐标 —— 否则每次点击
            //     都会先把光标拽到手指处再按，用户看到的是「一点就偏」。
            pad.onButton = { button, x, y, down, fromDoubleTap ->
                lastPoint = NormalizedPoint(x, y)
                // 按键帧单独留痕：真机验收要按 host 日志数 down/up 的配对，
                // 而「谁发的这一帧」（手势 / 锁存）只有这一侧说得清。
                Log.i(
                    "NYCDESK",
                    "gesture_out=button button=" + button + " down=" + down +
                        " double=" + fromDoubleTap + " at=" + x + "," + y,
                )
                // 键盘避让的关注点 = 最后一次按下的远端落点（键盘开着时按新落点重算上移）。
                if (down) onRemoteClickFocus(y)
                val s = session
                val action = if (down) "按下" else "抬起"
                if (s == null) {
                    coordReadout.text = "坐标：($x, $y)  ·  ${button}键$action（模拟预览，未发包）"
                } else {
                    val absolute = inputMode == PointerMotionPlanner.Mode.Absolute
                    inputExecutor.execute {
                        try {
                            if (absolute) {
                                s.sendClick(NormalizedPoint(x, y), button, down, fromDoubleTap)
                            } else {
                                s.sendButtonPreservingCursor(button, down)
                            }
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

            // 滚轮不再走输入面/双指：半透明滚轮条（buildWheelBar）与鼠标面板 ▲/▼
            // 共用 verticalWheel（= wheelHandler(horizontal = false)），协议字段与日志口径不变。

            // 直连模式下点画面 = 只做焦点探测，不弹键盘（NYCD-488）：默认直连之后每点一下
            // 画面都弹系统 IME，点按被键盘开/收吃掉、远端光标走不动。弹键盘只留明确入口：
            // 底栏键盘槽（dock_keyboard）与进直连模式（enterDirectMode）。
            pad.onTap = { _, _ ->
                if (keyboardDirect) directFocusKnown = true
            }

            pad.onRelease = {
                // 语义已收窄：只有「手势被取消且当时确实按着键」才会走到这里（View 侧保证）。
                // 普通抬手不再发 ReleaseAll，否则每点一下就撤销远端全部按键状态。
                // 锁存状态必须跟着清：ReleaseAll 已经在远端抬起了所有键，本地再显示「按住」就是假状态。
                releaseMouseButtons("gesture_cancel")
                planner.reset()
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
        }
        // 双指手势无法从 adb 表达（见 DebugGestureProbe 的说明），调试变体才注册这条注入通道；
        // release 构建里 attach 立即返回，不存在可被外部触发的输入路径。
        DebugGestureProbe.attach(
            this,
            { inputPad },
            { keyboardPanel?.field },
            {
                viewport.reset()
                planner.reset()
                refreshGeometry()
            },
            { dock },
            { null },
            panelProvider = { mousePanel },
            zoomProvider = { value ->
                when (value.lowercase(Locale.US)) {
                    "fit" -> resetZoomToFit()
                    "actual", "100" -> zoomToActualSize()
                    "in" -> zoomStep(ZOOM_STEP_FACTOR)
                    "out" -> zoomStep(1.0 / ZOOM_STEP_FACTOR)
                    else -> Log.i("NYCDESK", "probe_zoom=invalid value=$value")
                }
            },
            sensitivityProvider = { percent -> setWheelSensitivity(percent / 100f) },
            statsProvider = {
                val s = session
                if (s == null) "sent=- echo=- session=none" else "sent=${s.sentCount} echo=${s.echoCount}"
            },
        )
        DebugGestureProbe.bindSend { keyboardPanel?.sendButton?.performClick() }
    }

    /**
     * 网络恢复监听（STAB-03 的触发器 2）：网络重新可用时，若会话断着且非用户主动关，
     * 走 [maybeAutoReconnect] 补试。注册/注销与前台生命周期绑定（[onStart]/[onStop]），
     * 后台期间的网络恢复交给回前台那条路。onAvailable 的到达线程不作承诺，一律 post 回主线程。
     */
    internal val networkReconnectCallback = object : ConnectivityManager.NetworkCallback() {
        override fun onAvailable(network: Network) {
            main.post { maybeAutoReconnect("网络恢复") }
        }
    }

    internal var networkReconnectWatchRegistered = false

    /** 距上一次「在主页按返回」的毫秒数；没按过（或已经用掉了）为 null。 */
    internal var lastHomeBackAt: Long? = null

    @Suppress("DEPRECATION")
    override fun onBackPressed() {
        handleBack()
    }

    /**
     * 整页日志是从哪一页打开的：关闭时回到那里，而不是固定回主页（NYCD-196）。
     *
     * 整页日志借走页面区域（不是独立页面，导航里也没有它），所以「从哪来回哪去」只能自己记：
     * 从主控端点「查看全部」再返回，落在主控页 —— 用户才认为日志被关掉了。
     */
    internal var logReturnPage = AppShell.Page.ROLE

    /** 添加/编辑被控端的三个框 + 一行就地报错（错误就地显示，不关对话框）。 */
    internal class DirectTargetForm(
        val body: LinearLayout,
        val name: EditText,
        val host: EditText,
        val port: EditText,
        val error: TextView,
    )

    /**
     * 添加/编辑对话框：名称 + 地址（pin 不再摆在必经路径上）+ 一行就地报错。
     *
     * [advanced] 是「高级：手动指定服务端指纹」的开关，[pinBox] 是折叠起来的那个输入框
     * （标签与输入框一起藏，藏一个会在表单里留一个孤立标签）。
     */
    internal class ServerForm(
        val body: LinearLayout,
        val name: EditText,
        val addr: EditText,
        val advanced: CheckBox,
        val pinBox: LinearLayout,
        val pin: EditText,
        val error: TextView,
    )

    /**
     * 把 SurfaceView 的**缓冲**尺寸钉在解码帧的像素上（而不是图层矩形上）。
     *
     * 为什么不钉（= 默认行为）会花屏：SurfaceView 的缓冲几何跟随视图尺寸，而视图矩形在
     * 每次缩放/拖动里都会变（见 [applyVideoGeometry]）。`MediaCodec` 是按 configure 时的
     * 输出格式分配缓冲的，它**不知道**缓冲被换了几何，于是继续往一块形状已经变了的缓冲里写 ——
     * 2026-12-05 真机「缩放/拖动就花屏、同一段文字在不同位置反复出现」正是这种撕裂 + 重采样。
     *
     * 钉住之后：缓冲只随**帧像素**变（那是解码器自己报的格式，它当然知道），图层矩形只管
     * 「画多大」，由 SurfaceFlinger 整帧采样 —— 缩放/平移于是不可能再改到解码器的缓冲。
     *
     * 还没有任何帧时 `setSizeFromLayout()` 回到跟随视图：那一刻没有形状可说，猜一个不如不猜。
     */
    /// 最近一次钉给 SurfaceView 的缓冲尺寸（null = 跟随视图）。只用于读数与日志：
    /// 「算出来的矩形」与「真正落到 Surface 上的尺寸」必须是两个可分别断言的值。
    internal var surfaceBuffer: Pair<Int, Int>? = null

    /// 上一行 `video_geom_mismatch` 的原文：只在变化时打，避免每帧刷屏（与 geometry= 同口径）。
    internal var lastGeomMismatch: String = ""

    /// 最近一次自查的结论，进 `geometry=` 那一行（下一条现场读数不用再推理"护栏在不在"）。
    internal var lastGeomAudit: String = ""
    /** 屏上每个 dp 多少像素：手势的手感参数（24dp 橡皮筋、600dp/s 边缘平移）都是 dp 口径。 */
    internal val density: Float get() = resources.displayMetrics.density

    /**
     * 边缘自动平移的驱动：按帧把视口往光标顶出去的方向推，速度与「在带子里的深度」成正比。
     *
     * 三条停下来的条件：指尖不再是单指（双指手势接管 / 已抬手）、推力归零（离开带子）、
     * 或**推到画面边界**（applyPan 的夹取返回 false）。
     *
     * 为什么推力要在这里逐帧重算，而不是沿用 onTrack 算好的那一份：手指压在屏幕物理边缘
     * 时**不再产生新的位置上报**，而「顶到边之后继续往那边走」恰恰全靠按住不动的那段时间。
     * 只按 onTrack 算的旧实现每按住一次只走 200ms 的量（真机 4x 竖屏实测：3240px 的行程
     * 只走了 300px 就停，用户必须反复抖手指才挪得动，也就是他说的「到一边就到头」）。
     *
     * 为什么去掉「200ms 没有新上报就停」：那条规则原本防的是「手指停住画面自己一直滑」，
     * 但平移量本来就夹在 [RemoteViewport.panSlack] 里，推到底自然停 —— 不需要再用超时代替
     * 边界。代价是手指停在带子里不动时画面会一直走到边界，这与远端桌面软件的边缘滚动一致。
     */
    internal val edgePanRunnable = object : Runnable {
        override fun run() {
            edgePanScheduled = false
            if ((inputPad?.activePointers ?: 0) != 1) {
                if (diagReadout.on) Log.i("NYCDESK", "edge_pan_stop why=not_single pan=" + fmtPan())
                edgePanLastMs = 0L
                return
            }
            edgePanPush = edgePushAt(lastTrackX, lastTrackY)
            if (!edgePanPush.active) {
                if (diagReadout.on) Log.i("NYCDESK", "edge_pan_stop why=push_zero pan=" + fmtPan())
                edgePanLastMs = 0L
                return
            }
            val now = SystemClock.uptimeMillis()
            val dtMs = if (edgePanLastMs == 0L) 16L else (now - edgePanLastMs).coerceIn(8L, 48L)
            edgePanLastMs = now
            val (dx, dy) = EdgeAutoPan.panStep(edgePanPush, dtMs, density)
            val moved = viewport.applyPan(
                stage.width.toDouble(), stage.height.toDouble(),
                dx.toDouble(), dy.toDouble(),
            )
            if (diagReadout.on) logEdgePan(dx, dy, moved)
            if (!moved) {
                // 到边了：夹取自己说这一帧一像素都挪不动。**不注销** —— 指尖位置一变，
                // onTrack 会重新排帧，用户不必抬手重来。
                refreshGeometry()
                edgePanLastMs = 0L
                return
            }
            planner.reset()
            refreshGeometry()
            // 几何变了，同一个指尖位置对应的远端落点也变了：不重发的话画面滑走、光标留在原处
            // （真机上表现为「光标跟着桌面一起滑，不再在手指底下」），按住不动也就永远走不到
            // 另一半桌面 —— 而「按住不动把光标送过去」正是这个功能的全部意义。
            followCursorToFinger()
            scheduleEdgePan()
        }
    }

    /**
     * 橡皮筋回弹：松手/到边之后把显示位移收回去（约 150ms）。
     *
     * 每帧收 35%：0.65^9 ≈ 0.02，9 帧（≈150ms）就看不见了；一口气归零会显得「咯噔」一下。
     */
    internal val overscrollRunnable = object : Runnable {
        override fun run() {
            overscrollScheduled = false
            val more = viewport.settleOverscroll(OVERSCROLL_SETTLE_STEP)
            refreshGeometry()
            if (more) scheduleOverscrollSettle()
        }
    }

    /// 上一次打进日志的几何读数（只在变化时打，避免每帧刷屏）。
    internal var loggedGeometry: String = ""

    /**
     * 五条通道的发送端：媒体两路直接交给会话（与底栏同一个发送实现），
     * 画面与文件是本地界面动作（没有对应的协议消息，见报告里的协议缺口）。
     *
     * 媒体那五条**不在这里判「有没有会话」**：交给 [mediaLink]，由会话引用一处回答。
     * 曾经写成 `session?.startCamera() ?: NOT_CONNECTED`，而发送成功返回的也是 `null`，
     * 于是每一次成功的摄像头请求都被报成「尚未连接」（宿主那边同时收到了 `camera_request`）。
     */
    internal val controlLink = object : ControlLink {
        // 画面与文件是本地界面动作，除了「还没连上」之外没有别的失败形态：不包 try/catch，
        // 因为一个兜底的 RuntimeException 会把真正的编程错误（例如空指针）藏成一句提示语。
        override fun startDesktop(): String? {
            enterPictureUi()
            return null
        }

        override fun stopDesktop(): String? {
            leavePictureUi()
            return null
        }

        override fun startAudio(): String? = mediaLink.startAudio()

        override fun stopAudio(audioId: String): String? = mediaLink.stopAudio(audioId)

        override fun startCamera(): String? = mediaLink.startCamera()

        override fun stopCamera(cameraId: String): String? = mediaLink.stopCamera(cameraId)

        override fun setHostMute(muted: Boolean): String? =
            mediaLink.setHostMute(muted, ++hostAudioSeq)

        override fun openFiles(): String? {
            remoteBrowser?.start()
            return null
        }
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        // 沉浸式会在切后台、下拉通知栏、弹输入法之后被系统悄悄撤销。回到前台要重新进，
        // 否则用户会看到「全屏莫名其妙没了」，而且在会话里根本没法把它调回来。
        if (hasFocus && connected) applyImmersive(true)
    }

    override fun onConfigurationChanged(newConfig: Configuration) {
        super.onConfigurationChanged(newConfig)
        // 启动那一下的竖屏请求落地了就把规则交回系统，否则它会挡住会话中的转屏。
        releaseLaunchSnap(newConfig)
        // 转屏刻意**不重建** Activity（见 manifest 的 configChanges）：连接、解码器、手势状态
        // 都跟着保留，否则一转屏会话就断了。这里只重算几何 —— 画面尺寸变了，内容矩形、
        // 黑边、输入面的归一化基准、相对位移增益全都要跟着变。
        planner.reset()
        refreshGeometry()
        // 锁定态下那一行写的是「锁定·横/竖」，转屏之后那一极也变了。
        refreshOrientationLabels()
        // 回调里读到的宽高可能还是旧值（布局在下一帧才落定），再补一次。
        sessionPane.post {
            refreshGeometry()
            // 底栏在横竖屏之间换边（竖屏贴底 / 横屏贴右）：这一下会把槽位重排一次。
            placeSheet()
            placeMousePanel()
            // 滚轮条贴右缘中段：转屏/尺寸变化后按新 stage 重算位置。
            placeWheelBar()
        }
    }

    override fun onStart() {
        super.onStart()
        // 握手预算按「前台时间」记账（COL-259）：回到前台继续走剩余额度。
        ActiveBudget.resume()
        // 回到前台：会话还活着就重绘（Surface 可能已被系统回收），已经死了就补报断线原因 ——
        // 断线发生在后台时界面没人看，那条通知只能在这里补上。
        applyEffects(lifecycle.appForegrounded())
        // 用户 2026-12-16：「切换再返回会直接断联，需要重新连接」。
        // 根因：切后台期间 socket 被系统掐断，回前台只重画界面、不重建会话。
        // 这里补一条**回前台探活 + 自动重连**：只在「上次是连着、且不是用户主动断开」时才做。
        maybeAutoReconnect("回前台")
        // 前台期间 Wi-Fi 断/恢复的自愈触发器（STAB-03）：与回前台那条共用退避链与去重窗口。
        registerNetworkReconnectWatch()
        // 被控端可能是在后台被通知栏「点按断开」停掉的：回到前台必须重画一次被控页，
        // 否则用户看到的还是「被控中」而端口早已关闭。
        if (::hostEngine.isInitialized) renderControlled()
    }

    override fun onStop() {
        // 切到后台：界面不再更新，但会话必须保住。前台服务在连接开始时就起来了，
        // 这里只记状态，不停服务 —— 停了就等于把会话交给系统随时掐断。
        // 锁存的鼠标键必须在切后台前放掉：用户在别的应用里没法松开它，回来时远端
        // 会一直处于「按住」——「一点就变成拖」且找不到原因。
        // 握手期间切走是 COL-259 的现场：这一位让失败文案能说「本端可能被挂起」，
        // 而不是把原因推给一台其实在等的被控端。
        if (busy) connectWentBackground = true
        // 后台期间预算是停住的：用户切走的那几秒不该算成「对端没回应」（COL-259）。
        ActiveBudget.pause()
        // 网络恢复监听随前台生命周期注销：后台的网络恢复交给回前台那条路。
        unregisterNetworkReconnectWatch()
        releaseMouseButtons("background")
        applyEffects(lifecycle.appBackgrounded())
        super.onStop()
    }

    override fun onDestroy() {
        releaseSessionWakeLock()
        // 剪贴板监听器持有 Activity：无论是否 isFinishing 都要摘掉，否则旋转/重建就泄漏一个。
        detachClipboard()
        // 先停止接收摄像头帧并让录像工作线程完成 MP4 封装，避免留下未完成的媒体文件。
        // 两块录制器都要收尾：Activity 没了录像线程还挂着的话，MP4 永远等不到发布。
        recorderHost.stopAll()
        // 用户把 App 划掉：没有界面了，会话也不该继续占着宿主的单会话槽（宿主一次只服务一条会话）。
        // 只收网络资源，不碰界面 —— 此刻界面正在销毁。
        if (isFinishing) {
            applyEffects(lifecycle.userDisconnect())
            // 页面销毁前把锁存的键放掉，别把「按住」留给下一个进程。
            releaseMouseButtons("destroy")
            closeSessionResources()
        }
        // 注册线程跟着界面走：界面没了就别再持有旧 Activity 的回调。
        hostRegistration.stop()
        hostRegistrationKey = null
        // 引擎是进程级的；Activity 销毁时必须摘掉回调，否则它握着已经销毁的 View。
        if (::hostEngine.isInitialized) hostEngine.onChanged = null
        videoPath.release()
        cameraPlayback.release()
        videoDiagHandler.removeCallbacks(videoDiagTick)
        cameraWatchHandler.removeCallbacks(cameraWatchTick)
        inputExecutor.shutdownNow()
        fileIo.shutdownNow()
        super.onDestroy()
    }

    // 拆分后扩展函数访问不到 lateinit 的 backing field（`::field.isInitialized` 只能在类内写），
    // 这些一行转发就是原 `::field.isInitialized` 的等价物；字段本身仍是 internal。
    internal fun isCameraCanvasInitialized(): Boolean = ::cameraCanvas.isInitialized
    internal fun isCameraWindowInitialized(): Boolean = ::cameraWindow.isInitialized
    internal fun isConnectionHistoryBoxInitialized(): Boolean = ::connectionHistoryBox.isInitialized
    internal fun isControlPaneInitialized(): Boolean = ::controlPane.isInitialized
    internal fun isControlledServerDropdownInitialized(): Boolean = ::controlledServerDropdown.isInitialized
    internal fun isCursorOverlayInitialized(): Boolean = ::cursorOverlay.isInitialized
    internal fun isDirectDropdownInitialized(): Boolean = ::directDropdown.isInitialized
    internal fun isPageLogInitialized(): Boolean = ::pageLog.isInitialized
    internal fun isSensitivityBarInitialized(): Boolean = ::sensitivityBar.isInitialized
    internal fun isSensitivityLabelInitialized(): Boolean = ::sensitivityLabel.isInitialized
    internal fun isServerDropdownInitialized(): Boolean = ::serverDropdown.isInitialized
    internal fun isServerNoticeInitialized(): Boolean = ::serverNotice.isInitialized
    internal fun isSessionHostInitialized(): Boolean = ::sessionHost.isInitialized
    internal fun isSessionPaneInitialized(): Boolean = ::sessionPane.isInitialized
    internal fun isSettingsDeviceIdRowInitialized(): Boolean = ::settingsDeviceIdRow.isInitialized
    internal fun isStageInitialized(): Boolean = ::stage.isInitialized
    internal fun isStatusStripInitialized(): Boolean = ::statusStrip.isInitialized
    internal fun isVideoSurfaceInitialized(): Boolean = ::videoSurface.isInitialized

    internal fun isUnencryptedBadgeInitialized(): Boolean = ::unencryptedBadge.isInitialized

    internal fun isConnectStatusInitialized(): Boolean = ::connectStatus.isInitialized
    internal fun isControlMetaTextInitialized(): Boolean = ::controlMetaText.isInitialized

    internal fun isControlledLampLabelInitialized(): Boolean = ::controlledLampLabel.isInitialized
    internal fun isControlledNotificationActionInitialized(): Boolean = ::controlledNotificationAction.isInitialized
    internal fun isControlledRegistrationLineInitialized(): Boolean = ::controlledRegistrationLine.isInitialized
    internal fun isControlledSessionHintInitialized(): Boolean = ::controlledSessionHint.isInitialized
    internal fun isControlledStartButtonInitialized(): Boolean = ::controlledStartButton.isInitialized
    internal fun isHostEngineInitialized(): Boolean = ::hostEngine.isInitialized
    internal fun isPageHostInitialized(): Boolean = ::pageHost.isInitialized

    internal fun isControlledSegmentedInitialized(): Boolean = ::controlledSegmented.isInitialized
    internal fun isErrorTextInitialized(): Boolean = ::errorText.isInitialized
    internal fun isFullLogTextInitialized(): Boolean = ::fullLogText.isInitialized
    internal fun isLocalNetworkTextInitialized(): Boolean = ::localNetworkText.isInitialized
    internal fun isSettingsValuesInitialized(): Boolean = ::settingsValues.isInitialized
    internal fun isSettingsWheelLabelInitialized(): Boolean = ::settingsWheelLabel.isInitialized
    internal fun isStatusLeftInitialized(): Boolean = ::statusLeft.isInitialized
    internal fun isStatusMiddleInitialized(): Boolean = ::statusMiddle.isInitialized
    internal fun isStatusRightInitialized(): Boolean = ::statusRight.isInitialized

}
