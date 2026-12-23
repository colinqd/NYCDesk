package com.nycdesk.app

import android.Manifest
import android.app.*
import android.content.*
import android.content.ClipboardManager
import android.content.pm.*
import android.content.res.*
import android.graphics.*
import android.graphics.drawable.*
import android.media.*
import android.media.projection.*
import android.net.*
import android.os.*
import android.provider.*
import android.text.*
import android.util.Log
import android.util.TypedValue
import android.view.*
import android.view.animation.*
import android.view.inputmethod.*
import android.widget.*
import android.window.*
import com.nycdesk.app.capture.*
import com.nycdesk.app.clipboard.*
import com.nycdesk.app.connect.*
import com.nycdesk.app.crypto.*
import com.nycdesk.app.files.*
import com.nycdesk.app.input.*
import com.nycdesk.app.media.*
import com.nycdesk.app.net.*
import com.nycdesk.app.net.host.*
import com.nycdesk.app.protocol.*
import com.nycdesk.app.session.*
import com.nycdesk.app.view.*
import com.nycdesk.app.view.LocalAddresses
import java.io.*
import java.net.*
import java.util.*
import java.util.concurrent.*
import java.util.concurrent.atomic.*
import kotlin.math.*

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
 *   - 界面结构是「角色 × 连接方式」，判断集中在 [ConnectScreen]（纯 Kotlin）：主控端可用的只有
 *     信令服务器；直连与被控端在 Android 端标成「本端暂不支持」，不画假入口（docs/ui-ia.md §4）。
 */
class MainActivity : Activity() {
    // 角色与连接方式：界面只改这两个值，摆什么由 ConnectScreen.plan() 决定。
    // 角色现在由当前页决定（主控端 / 被控端两页各一份），不再是同一屏上的两张卡片。
    private val selectedRole: ConnectScreen.Role
        get() = if (currentPage == AppShell.Page.CONTROLLED) {
            ConnectScreen.Role.CONTROLLED
        } else {
            ConnectScreen.Role.CONTROLLER
        }
    internal var selectedMode = ConnectScreen.Mode.SIGNALING

    /// 被控端那一页的分段（与本端能力无关：两段都只能"看解释"，不能真的选起来连）。
    private var controlledMode = ConnectScreen.Mode.DIRECT
    private lateinit var modeSegmented: Ui.Segmented
    private lateinit var modeTagline: TextView
    private lateinit var directGroup: LinearLayout
    private lateinit var signalingGroup: LinearLayout
    private lateinit var capabilityNotice: TextView
    private lateinit var altButton: TextView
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
    private lateinit var connectButton: TextView
    private lateinit var previewButton: TextView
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

    // 远端目录（schema_rev 30，NYCD-234）：控制页「文件」卡里的浏览区。
    // barButton 返回的是 TextView（自绘圆角按钮），所以这里不能声明成 Button。
    internal var remoteBrowser: RemoteFileBrowser? = null

    /** 远端写操作能力层（会话建立时挂上；断开即失效）。 */
    internal var fileOps: FmRemoteOperations? = null

    /** 画面页的解码器/光标通道声明状态：每段会话起一次，断开复位，重连按断开时所在页恢复。 */
    internal val pictureSession = PictureSessionState()

    /** `host_audio` 的 seq 是必填回显键；每次请求自增（被控端只拿它对应回执）。 */
    private var hostAudioSeq: Long = 0

    // 被控端外放静音（schema_rev 29）：null = 还没收到过真实状态（界面必须显示"未知"）。
    internal var hostAudioMuted: Boolean? = null
    internal var hostAudioUnsupported: Boolean = false
    internal var hostAudioLastMessage: String = ""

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

    /// 三块抽屉（更多 / 详情 / 文件）：共用 [SessionDockLayout.sheet] 这一块几何。
    internal var moreSheet: LinearLayout? = null
    internal var detailSheet: LinearLayout? = null

    /// 键盘面板（COL-265）：**不**走 [SessionDockLayout.sheet] —— 它有自己的锚点，可拖到任意位置。
    internal var keyboardPanel: KeyboardPanelView? = null

    /// 抽屉里每一行的整行视图与「当前值」：状态只从状态机推、只经 [setDockRowValue] 落字。
    internal val dockRows = LinkedHashMap<String, View>()
    internal val dockRowValues = LinkedHashMap<String, TextView>()

    /// 详情抽屉里的读数（画面 / 链路 / 丢弃 / 目标屏）：1Hz 刷新，**不跟帧走**。
    internal var infoText: TextView? = null
    internal val infoRate = LinkRate()
    internal val infoTicker = Handler(Looper.getMainLooper())

    /// 诊断读数（顶上那条调试读数 + 详情里的连接详情块）：跨会话记住，与哪块面板开着无关。
    internal var diagReadout = DiagReadout()

    // 文件传输面板（NYCD-141）：入口是底栏上的「文件」槽，点一次就进面板。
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
        override fun barButton(label: String, onClick: () -> Unit): TextView =
            this@MainActivity.barButton(label, onClick)
        override fun sheetContainer(title: String, closeDescription: String): LinearLayout =
            this@MainActivity.sheetContainer(title, closeDescription)
        override fun scrollBody(content: View): ScrollView = this@MainActivity.scrollBody(content)
        override fun postUi(block: () -> Unit) {
            runOnUiThread(block)
        }
        override fun showFileOverlay() {
            applyOverlay(SessionOverlay(file = true), "file")
        }
        override fun startPickFile(intent: Intent, requestCode: Int) {
            startActivityForResult(intent, requestCode)
        }
        override fun transferController(): FileTransferController? = fileTransfer
        override val fileExecutor: ExecutorService get() = fileIo
        override fun fileRejection(detail: String) {
            // 同一条原因只上报一次：面板每 1Hz 重画一次，重复上报会把控制页的说明刷成噪声。
            if (sessionControl.fileProblem == detail) return
            sessionControl.onFileRejected(detail)
        }
        override fun onFilePaneUpdated() {
            updateDockStates()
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
    }

    internal val filePane: FilePaneController by lazy {
        FilePaneController(filePaneHost, this, { openFileManager() }) { pasteRemoteClipboard() }
    }
    internal val fileManagerPage: FileManagerPageController by lazy {
        FileManagerPageController(fileManagerHost, this, ui) {
            fileManagerPage.closeManager()
            filePane.pickForSend()
        }
    }

    /** 面板本体（会话页那块浮层）：仍在 Activity 的 z 序与底栏放置逻辑里用。 */
    internal val filePanel: LinearLayout? get() = filePane.panel
    /// SAF 选文件后的打开 + 建源在后台线程做：`openFileDescriptor` 是 I/O，主线程碰它就是
    /// 一次 StrictMode 违规（NYCD-100 的同一类病）。
    private val fileIo: ExecutorService = Executors.newSingleThreadExecutor()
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
    internal var wheelSensitivity: Float = TouchGestureTracker.DEFAULT_WHEEL_SENSITIVITY

    /// 灵敏度那一行的读数与滑杆（只在「更多」展开时可见）。
    internal lateinit var sensitivityLabel: TextView
    internal lateinit var sensitivityBar: SeekBar

    /// 远端锁屏 / 隐私屏（schema_rev 12）。
    ///
    /// 状态机单独成类（`session/RemoteControlState.kt`，纯 Kotlin + JVM 单测）：这个功能
    /// 有两处「看起来对」的错法——锁屏后让用户以为断线了、隐私屏降级却报成功——都只有把
    /// 判断从点击回调里挪出来才钉得住。
    internal val remoteControl = RemoteControlState()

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
     * 收到结论立刻置 null；磁盘上永远只有密文。开关关掉时 [UnlockSecretStore] 自己会清。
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

    /** 本次在途解锁的明文，仅用于成功之后写回 Keystore；收到 ack 即清空引用。 */
    internal var pendingUnlockPassword: String? = null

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
    private lateinit var topBarTitle: TextView
    private lateinit var navItems: LinkedHashMap<AppShell.Page, LinearLayout>
    private lateinit var navIcons: LinkedHashMap<AppShell.Page, ImageView>
    private lateinit var statusLeft: TextView
    private lateinit var statusMiddle: TextView
    private lateinit var statusRight: TextView
    private lateinit var pageHost: FrameLayout

    private lateinit var pageRole: View
    private lateinit var pageController: View
    private lateinit var pageControlled: View
    private lateinit var pageSettings: View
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
     * 纯 Kotlin（[com.nycdesk.app.session.SessionLifecycle]），JVM 单测覆盖；这里只按它返回的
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

    /**
     * 应用骨架：顶栏 → 页面 → 底部导航 → 状态条（规格 §2 的 Material 等价物）。
     *
     * 页面只建一次、放在一个 FrameLayout 里：会话覆盖层挂在主控页上，每次切页重建会把
     * 正在进行的连接界面一起丢掉。
     */
    private fun buildRoot(): View {
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(ui.color(R.color.nyc_bg))
        }
        topBar = buildTopBar()
        root.addView(
            topBar,
            LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ui.px(R.dimen.nyc_topbar_height),
            ),
        )
        pageHost = FrameLayout(this).apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f)
        }
        pageRole = buildRolePage()
        pageController = buildControllerPage()
        pageControlled = buildControlledPage()
        pageSettings = buildSettingsPage()
        pageLog = buildLogPage()
        for (page in listOf(pageRole, pageController, pageControlled, pageSettings, pageLog)) {
            pageHost.addView(
                page,
                FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT,
                ),
            )
        }
        root.addView(pageHost)
        bottomNav = buildBottomNav()
        root.addView(
            bottomNav,
            LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ui.px(R.dimen.nyc_nav_height),
            ),
        )
        statusBar = buildStatusBar()
        root.addView(
            statusBar,
            LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ui.px(R.dimen.nyc_statusbar_height),
            ),
        )
        showPage(AppShell.Page.ROLE)
        return root
    }

    /** 顶栏：品牌方块 + 产品名 + 当前页标题 + 日志入口 + 状态徽标（规格 §2 顶栏的 Material 版）。 */
    private fun buildTopBar(): View {
        val bar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setBackgroundColor(ui.color(R.color.nyc_surface))
            setPadding(dp(16), 0, dp(8), 0)
            elevation = dp(1).toFloat()
        }
        bar.addView(TextView(this).apply {
            text = "NY"
            setTextSize(TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.nyc_text_small))
            gravity = Gravity.CENTER
            setTextColor(Color.WHITE)
            background = GradientDrawable().apply {
                cornerRadius = dp(8).toFloat()
                setColor(ui.color(R.color.nyc_primary))
            }
            layoutParams = LinearLayout.LayoutParams(dp(26), dp(26)).apply { rightMargin = dp(8) }
        })
        bar.addView(TextView(this).apply {
            text = AppShell.BRAND
            setTextSize(TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.nyc_text_page))
            setTypeface(Typeface.DEFAULT_BOLD)
            setTextColor(ui.color(R.color.nyc_text))
        })
        topBarTitle = TextView(this).apply {
            setTextSize(TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.nyc_text_body))
            setTextColor(ui.color(R.color.nyc_text_muted))
            setPadding(dp(8), 0, 0, 0)
        }
        bar.addView(
            topBarTitle,
            LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f),
        )
        // 顶栏不再有日志按钮（NYCD-186）：它与两页底部的日志盒重复，整条删掉。
        // 整页日志的入口在两个日志盒的标题行（「查看全部」），见 LogBoxActions。
        //
        // 顶栏也不再挂状态徽标（2026-12-13）：它与底部状态条说的是同一件事，
        // 于是同一屏顶部一个「已连接」、底部一个「已连接」。状态词只有状态条那一处。
        return bar
    }

    /** 底部导航：主页 / 被控端 / 主控端 / 设置（规格 §2 侧栏的 Material 版）。 */
    private fun buildBottomNav(): View {
        val bar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setBackgroundColor(ui.color(R.color.nyc_surface))
            elevation = dp(1).toFloat()
        }
        navItems = LinkedHashMap()
        navIcons = LinkedHashMap()
        for (page in AppShell.NAV) {
            val item = LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER
                isClickable = true
                isFocusable = true
                contentDescription = AppShell.navDescription(page)
                setOnClickListener { showPage(page) }
            }
            val icon = ui.icon(navIcon(page), R.color.nyc_text_muted)
            item.addView(icon, LinearLayout.LayoutParams(dp(22), dp(22)))
            val label = TextView(this).apply {
                text = page.navLabel
                setTextSize(TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.nyc_text_small))
                setTextColor(ui.color(R.color.nyc_text_muted))
                gravity = Gravity.CENTER
            }
            item.addView(
                label,
                LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
                ).apply { topMargin = dp(2) },
            )
            item.tag = label
            bar.addView(
                item,
                LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f),
            )
            navItems[page] = item
            navIcons[page] = icon
        }
        return bar
    }

    private fun navIcon(page: AppShell.Page): Int = when (page) {
        AppShell.Page.ROLE -> R.drawable.ic_nav_role
        AppShell.Page.CONTROLLED -> R.drawable.ic_nav_controlled
        AppShell.Page.CONTROLLER -> R.drawable.ic_nav_controller
        AppShell.Page.SETTINGS -> R.drawable.ic_nav_settings
    }

    /** 状态条：连接状态 · 被控状态 · 版本（规格 §2）。 */
    private fun buildStatusBar(): View {
        val bar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setBackgroundColor(ui.color(R.color.nyc_surface))
            setPadding(dp(16), 0, dp(16), 0)
        }
        statusLeft = statusCell()
        statusMiddle = statusCell()
        statusRight = statusCell()
        bar.addView(statusLeft)
        bar.addView(
            statusMiddle,
            LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f),
        )
        bar.addView(statusRight)
        return bar
    }

    private fun statusCell(): TextView = TextView(this).apply {
        setTextSize(TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.nyc_text_small))
        setTextColor(ui.color(R.color.nyc_text_muted))
        isSingleLine = true
        ellipsize = TextUtils.TruncateAt.END
    }

    /**
     * 主页（这次改版的新首页，规格 §4.1）：hero + 两张 role-card。
     *
     * 为什么要有这一页：改前首页直接是连接表单，用户先看到一排输入框，才在卡片上读到自己
     * 其实是「主控端」。先选角色，再谈怎么连 —— 被控端的入口也才有地方摆（哪怕本端还没实现）。
     */
    private fun buildRolePage(): View {
        val scroll = ui.page()
        val col = ui.column(scroll)
        val hero = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
            setPadding(0, dp(32), 0, dp(24))
        }
        hero.addView(
            ImageView(this).apply { setImageResource(R.mipmap.ic_launcher) },
            LinearLayout.LayoutParams(dp(64), dp(64)),
        )
        hero.addView(TextView(this).apply {
            text = AppShell.BRAND
            setTextSize(TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.nyc_text_hero))
            setTypeface(Typeface.DEFAULT_BOLD)
            setTextColor(ui.color(R.color.nyc_text))
            gravity = Gravity.CENTER
            setPadding(0, dp(8), 0, 0)
        })
        hero.addView(TextView(this).apply {
            text = AppShell.HERO_SUBTITLE
            setTextSize(TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.nyc_text_body))
            setTextColor(ui.color(R.color.nyc_text_muted))
            gravity = Gravity.CENTER
            setPadding(dp(8), dp(6), dp(8), 0)
        })
        col.addView(hero)
        col.addView(
            roleCard(
                AppShell.Page.CONTROLLER,
                "主控端",
                "我在控制别人：连到另一台设备",
                R.drawable.ic_nav_controller,
            ).root,
            ui.cardParams(),
        )
        col.addView(
            roleCard(
                AppShell.Page.CONTROLLED,
                "被控端",
                "允许别人控制我：这台手机变成被控端",
                R.drawable.ic_nav_controlled,
            ).root,
            ui.cardParams(),
        )
        col.addView(
            ui.hint(
                "两个角色要各选一次：手机当主控端时，被控设备在桌面端打开「被控端」。",
            ),
        )
        return scroll
    }

    private fun roleCard(page: AppShell.Page, title: String, desc: String, iconRes: Int): Ui.Card {
        val card = ui.card()
        val row = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        row.addView(ui.icon(iconRes), LinearLayout.LayoutParams(dp(28), dp(28)).apply { marginEnd = dp(12) })
        val texts = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        texts.addView(
            ui.text(title, R.dimen.nyc_text_page, R.color.nyc_text).apply {
                setTypeface(Typeface.DEFAULT_BOLD)
            },
        )
        texts.addView(ui.hint(desc))
        row.addView(texts, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        row.addView(ui.text("›", R.dimen.nyc_text_page, R.color.nyc_text_weak))
        card.body.addView(row)
        card.root.isClickable = true
        card.root.isFocusable = true
        card.root.contentDescription = title + "：" + desc
        card.root.setOnClickListener { showPage(page) }
        return card
    }

    /**
     * 主控端页（规格 §4.3，NYCD-186 调整）：page-top → 连接方式（分段 + 当前方式的字段 + 主操作）
     * → 连接历史 → 详情（可折叠）→ 连接日志（可收起）。
     *
     * 设备信息卡去掉了：用户原话「主控端和被控端页面的设备信息卡片和内容都相同，同一移动到
     * 设置页面显示」，现在只在设置页出现一次。
     */
    private fun buildControllerPage(): View {
        val host = FrameLayout(this)
        val scroll = ui.page()
        val col = ui.column(scroll)
        // 页名只在顶栏（`topBarTitle`）说一次：页内再排一个大标题等于同一屏写两遍。

        // ① 连接方式：分段 + 只摆当前方式需要的字段 + 每屏唯一的主动作（ConnectScreen.plan 给结论）。
        val modeCard = ui.card("连接方式")
        modeSegmented = ui.segmented(
            listOf(ConnectScreen.Mode.DIRECT.label, ConnectScreen.Mode.SIGNALING.label),
        ) { index ->
            switchMode(if (index == 0) ConnectScreen.Mode.DIRECT else ConnectScreen.Mode.SIGNALING)
        }
        modeCard.body.addView(modeSegmented, ui.matchWrap())
        modeTagline = ui.hint("")
        modeCard.body.addView(modeTagline)

        directGroup = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        // 已保存的被控端：选中的那台就是这次要连的目标（没有第二个地方描述地址与端口）。
        directGroup.addView(ui.label("已保存的被控端"))
        directDropdown = DropdownPicker(
            this,
            onPick = ::pickDirectTarget,
            onAdd = { showDirectTargetDialog(editAddr = null) },
            onEdit = { showDirectTargetDialog(editAddr = directBook.selected) },
            onDelete = { directBook.selectedTarget()?.let { confirmDeleteDirectTarget(it.addr) } },
        )
        directGroup.addView(directDropdown, ui.matchWrap())
        directCodeInput = ui.field(
            directGroup,
            ConnectScreen.Field.PAIRING_CODE.label,
            "被控端显示的码，例如 ABCD-2345",
        )
        modeCard.body.addView(directGroup)

        signalingGroup = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        signalingGroup.addView(ui.label(ConnectScreen.Field.SERVER.label))
        serverDropdown = DropdownPicker(
            this,
            onPick = ::pickServer,
            onAdd = { showServerFormDialog(editAddr = null) },
            onEdit = { serverBook.selectedServer()?.let { showServerFormDialog(editAddr = it.addr) } },
            onDelete = ::deleteSelectedServer,
        )
        signalingGroup.addView(serverDropdown, ui.matchWrap())
        serverNotice = ui.text("", R.dimen.nyc_text_small, R.color.nyc_success).apply {
            visibility = View.GONE
        }
        signalingGroup.addView(serverNotice)
        signalingGroup.addView(ui.label(ConnectScreen.Field.PAIRING_CODE.label))
        connectStringInput = EditText(this).apply {
            hint = "ABCD-1234（只填配对码；服务器在上面选）"
            setTextSize(TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.nyc_text_hero))
            setTextColor(ui.color(R.color.nyc_text))
            setHintTextColor(ui.color(R.color.nyc_text_weak))
            isSingleLine = true
            background = getDrawable(R.drawable.bg_field)
            setPadding(dp(12), dp(12), dp(12), dp(12))
            minHeight = dp(52)
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            ).apply { setMargins(0, dp(2), 0, dp(6)) }
        }
        signalingGroup.addView(connectStringInput)
        // 「这一页只填配对码…请到直连页用」那段整段删掉（用户 2026-12-18 的三问答不全「必须」）：
        // 上方分段控件已经把两种方式摆在同一处，字段 hint 也写了「只填配对码；服务器在上面选」；
        // 再用两行解释"这一页与那一页不是同一个输入框"，是在替用户理解控件。
        inputHint = ui.hint("")
        inputHint.visibility = View.GONE
        signalingGroup.addView(inputHint)
        modeCard.body.addView(signalingGroup)

        // ④ 能力说明：本端暂不支持时，这里说清缺什么、这次该用哪个方式（必须能照做）。
        capabilityNotice = ui.notice("").apply { visibility = View.GONE }
        modeCard.body.addView(capabilityNotice, ui.matchWrap().apply { topMargin = dp(8) })

        // ⑤ 状态区：这里**不写状态词**（未连接 / 连接中 / 已连接 / 失败 归底部状态条，
        // 2026-12-13 去重）。连接过程中的「现在在做什么」由下面那行进度说明负责，
        // 失败原因由错误行负责 —— 各自答一个问题，不互相重复。
        errorText = ui.text("", R.dimen.nyc_text_body, R.color.nyc_danger).apply {
            visibility = View.GONE
            setPadding(0, dp(4), 0, 0)
        }
        modeCard.body.addView(errorText)
        connectStatus = ui.text("", R.dimen.nyc_text_body, R.color.nyc_text_muted).apply {
            visibility = View.GONE
            setPadding(0, dp(4), 0, 0)
        }
        modeCard.body.addView(connectStatus)

        // ⑥ 每屏只有一个主操作。不可用时禁用，出路在下面的 altButton 上。
        connectButton = ui.button("连接", Ui.Kind.PRIMARY)
        modeCard.body.addView(connectButton, ui.matchWrap().apply { topMargin = dp(10) })
        altButton = TextView(this).apply {
            setTextSize(TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.nyc_text_title))
            setTextColor(ui.color(R.color.nyc_primary))
            gravity = Gravity.CENTER
            minHeight = dp(44)
            isClickable = true
            isFocusable = true
            visibility = View.GONE
            setOnClickListener {
                val plan = ConnectScreen.plan(selectedRole, selectedMode, ConnectScreen.Capability.ANDROID)
                plan.alt?.let { switchMode(it.mode) }
            }
        }
        modeCard.body.addView(altButton)
        col.addView(modeCard.root, ui.cardParams())

        // 「详情（pin、端点与诊断）」整张卡删掉了（NYCD-186 简化）：它的每一行都已在别处有答案 ——
        // pin 状态在下拉那一行、会话 pin 的值在设置页、连的是谁在连接历史、失败原因在连接日志。
        // 唯一独有的两样（端点来源、直连失败的技术细节）改成连接时写进连接日志，不再单开一张卡。

        // ⑦ 连接历史：设置页那三张角色卡删掉之后，「连过哪几台、成了没有」留在这里。
        // 每行是 目标 + 「方式 · 多久以前 · 结果」；清空按钮的可用性由 ConnectionHistoryModel 给
        // （没数据时它不出现，假按钮比没有按钮更糟）。
        val historyCard = ui.card("连接历史", null)
        val historyHead = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        connectionClearAction = ui.action(ConnectionHistoryModel.CLEAR_TEXT) {
            confirmClearConnectionHistory()
        }
        // 清空放在卡片右上：占位文字吃掉剩余宽度，按钮就靠右了。
        historyHead.addView(ui.hint(""), LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        historyHead.addView(connectionClearAction)
        historyCard.body.addView(historyHead, ui.matchWrap())
        connectionHistoryBox = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        historyCard.body.addView(connectionHistoryBox)
        connectionHistoryEmpty = ui.emptyLine(ConnectionHistoryModel.EMPTY_TEXT)
        historyCard.body.addView(connectionHistoryEmpty)
        col.addView(historyCard.root, ui.cardParams())

        // ⑧ 连接日志（固定两行预览）：现场出问题时「刚才那一步做了什么」只能靠这一份。
        val logCard = ui.card("连接日志", "只在本机内存里")
        val logBox = ui.logBox("最近记录")
        logBox.addHeaderAction(LogBoxActions.VIEW_ALL_TEXT) { showLogPage() }
        logBox.addHeaderAction(LogBoxActions.CLEAR_TEXT) { clearConnectLog() }
        logBoxes.add(logBox)
        logCard.body.addView(logBox.view)
        logCard.body.addView(ui.hint(LogBoxActions.CLEAR_NOTE))
        col.addView(logCard.root, ui.cardParams())

        // 会话页是一整块覆盖层：画面铺满整个主控区（否则全屏无从谈起）。
        sessionPane = buildSessionPane().apply {
            visibility = View.GONE
        }
        host.addView(
            scroll,
            FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT,
            ),
        )
        host.addView(
            sessionPane,
            FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT,
            ),
        )
        // 会话控制页（COL-267）：连接成功后的落地页。它必须**先**存在（而不是连上时才建）：
        // 连接线程落回界面时要立刻换页，现场建视图会让第一帧闪一下旧页面。
        controlPane = buildControlPage().apply { visibility = View.GONE }
        host.addView(
            controlPane,
            FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT,
            ),
        )
        // 摄像头浮窗挂在**两个页面的共同父容器**上：控制页与画面页看的是同一块画布，
        // 且它在两页之上浮动（挂进 stage 就只有画面页看得见，2026-12-11 的坑）。
        sessionHost = host
        host.addView(buildCameraWindow())
        host.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> placeCameraWindow() }
        renderServerRow()
        renderDirectTargetRow()
        renderConnectionHistory()
        renderScreen()
        return host
    }

    /**
     * 被控端页：连接方式 → 开启监听（配对码 + 三态按钮）→ 入站历史 → 本机网络地址 → 日志。
     *
     * 2026-12-18（用户）：整页与桌面端被控页同序 —— **先选连接方式，再设配对码，最后才是那颗
     * 真的开始监听的按钮**。原来配对码与按钮都塞在「连接方式」卡里，两种方式的字段与主操作
     * 混在一起，看不出"选哪张卡决定怎么听"。设备信息仍然只在设置页出现一次（NYCD-186）。
     * 媒体授权卡整段删除（用户 2026-12-10：三项全部默认开启、不设关闭选项）。
     */
    private fun buildControlledPage(): View {
        val scroll = ui.page()
        val col = ui.column(scroll)
        // 页名只在顶栏说一次（同主控页）。

        // 设备信息卡去掉了（NYCD-186）：与主控页那张一字不差，现在只在设置页出现一次。
        //
        // 这一行原来是「状态：等待连接 · 捕获范围：…」：状态词与底部状态条重复（2026-12-13），
        // 删掉之后只剩**捕获范围**——那是 NYCD-197 的真事实（Android 14 的系统对话框可能只
        // 录一个 App），而且没有别处能读到它。它跟着「开启监听」那颗按钮走，见 renderControlled。

        // ① 连接方式：选走哪条路（直连 / 信令服务器）。这一页**只**摆当前那一组。
        val modeCard = ui.card("连接方式")
        controlledSegmented = ui.segmented(
            listOf(ConnectScreen.Mode.DIRECT.label, ConnectScreen.Mode.SIGNALING.label),
        ) { index ->
            controlledMode = if (index == 0) ConnectScreen.Mode.DIRECT else ConnectScreen.Mode.SIGNALING
            renderScreen()
        }
        modeCard.body.addView(controlledSegmented, ui.matchWrap())
        controlledNotice = ui.notice("").apply { visibility = View.GONE }
        modeCard.body.addView(controlledNotice, ui.matchWrap().apply { topMargin = dp(8) })

        controlledDirectGroup = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        controlledPortInput = ui.field(
            controlledDirectGroup,
            HostTexts.PORT_LABEL,
            HostTexts.PORT_HINT,
        ).apply {
            isSingleLine = true
            inputType = android.text.InputType.TYPE_CLASS_NUMBER
            setText(HostSession.DEFAULT_PORT.toString())
            addTextChangedListener(object : TextWatcher {
                override fun beforeTextChanged(s: CharSequence?, a: Int, b: Int, c: Int) {}
                override fun onTextChanged(s: CharSequence?, a: Int, b: Int, c: Int) {}
                override fun afterTextChanged(s: Editable?) = renderControlled()
            })
        }
        controlledDirectGroup.addView(ui.label(HostTexts.FINGERPRINT_LABEL))
        controlledFingerprint = ui.text(
            "读取中…",
            R.dimen.nyc_text_small,
            R.color.nyc_text_muted,
        ).apply {
            typeface = Typeface.MONOSPACE
            setTextIsSelectable(true)
        }
        controlledDirectGroup.addView(controlledFingerprint)
        controlledDirectGroup.addView(ui.hint(HostTexts.FINGERPRINT_HINT))
        modeCard.body.addView(controlledDirectGroup)

        controlledSignalingGroup = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        // 一台服务器的下拉 + 旁边的添加/编辑/删除（用户 2026-12-18：列表改成下拉，
        // 上次用的那台就是合上时显示的那一台）。判据全在 ServerListModel.dropdown。
        controlledSignalingGroup.addView(ui.label("信令服务器"))
        controlledServerDropdown = DropdownPicker(
            this,
            onPick = ::pickServer,
            onAdd = { showServerFormDialog(editAddr = null) },
            onEdit = { serverBook.selectedServer()?.let { showServerFormDialog(editAddr = it.addr) } },
            onDelete = ::deleteSelectedServer,
        )
        controlledSignalingGroup.addView(controlledServerDropdown, ui.matchWrap())
        controlledRegistrationLine = ui.hint("注册状态：未开始").apply {
            setTextIsSelectable(true)
        }
        controlledSignalingGroup.addView(controlledRegistrationLine)
        controlledSignalingGroup.addView(
            ui.hint("没选中任何一台时只有直连可用；监听起来之后才会注册，断开即撤掉。"),
        )
        modeCard.body.addView(controlledSignalingGroup)

        // 「主控端（桌面或另一台手机）用『直连』填这台手机的地址、端口与配对码」删掉：
        // 同屏已经显示端口、配对码与三态按钮，这句只是把它们再念一遍（三问答不全「必须」）。
        col.addView(modeCard.root, ui.cardParams())

        // ② 开启监听：配对码 → 三态按钮 → 这一轮的说明（与桌面端同序，用户 2026-12-18 定）。
        //
        // 三态按钮只说宿主真实状态：未监听=蓝「开启监听」、监听中无连接=红「等待连接」、
        // 有连接=绿「连接中」（颜色见 hostButtonKind，文字见 HostTexts.buttonLabel）。
        // 再点一次 = 停止监听（[onControlledPrimary]），宿主与注入能力一起收掉。
        val listenCard = ui.card("开启监听")
        // 「直连只打开本机端口；信令服务器还会把本机注册到上面选中的那台。两种方式都要配对码。」
        // 与桌面端同步删除（桌面同一句是用户点名删的那段「两条路同时成立」）：
        // 分段控件已经选定了方式，下面那格就是配对码 —— 行为不需要用一句话再解释一遍。
        listenCard.body.addView(controlledLampRow(), ui.matchWrap().apply { topMargin = dp(4) })
        controlledPairCodeInput = ui.field(
            listenCard.body,
            HostTexts.PAIR_CODE_LABEL,
            HostTexts.PAIR_CODE_HINT,
        ).apply {
            typeface = Typeface.MONOSPACE
            setText(HostPairCode.generate())
            addTextChangedListener(object : TextWatcher {
                override fun beforeTextChanged(s: CharSequence?, a: Int, b: Int, c: Int) {}
                override fun onTextChanged(s: CharSequence?, a: Int, b: Int, c: Int) {}
                override fun afterTextChanged(s: Editable?) = renderControlled()
            })
        }
        listenCard.body.addView(
            ui.hint("配对码只在这台手机上显示，主控端要用它认证；断开后重新开始会换一个新码。"),
        )
        controlledStartButton = ui.button(HostTexts.BUTTON_START, Ui.Kind.PRIMARY) {
            onControlledPrimary()
        }
        listenCard.body.addView(controlledStartButton, ui.matchWrap().apply { topMargin = dp(10) })
        controlledSessionHint = ui.hint("")
        listenCard.body.addView(controlledSessionHint, ui.matchWrap().apply { topMargin = dp(6) })
        controlledNotificationAction = ui.action("打开通知设置") {
            try {
                startActivity(
                    Intent(Settings.ACTION_APP_NOTIFICATION_SETTINGS)
                        .putExtra(Settings.EXTRA_APP_PACKAGE, packageName),
                )
            } catch (e: Exception) {
                Toast.makeText(this, "打不开通知设置：${e.message}", Toast.LENGTH_LONG).show()
            }
        }.apply { visibility = View.GONE }
        listenCard.body.addView(controlledNotificationAction, ui.matchWrap())
        col.addView(listenCard.root, ui.cardParams())

        // 入站连接历史：这一版还没有落盘记录（授权只在本进程生命周期内有效），
        // 所以用「被控已支持」的空态，而不是「本端暂不支持」——后者现在是假话。
        val inboundCard = ui.card("入站连接历史", null)
        val inbound = ConnectionHistoryModel.inbound(emptyList(), System.currentTimeMillis(), supported = true)
        inboundCard.body.addView(ui.emptyLine(inbound.emptyText))
        col.addView(inboundCard.root, ui.cardParams())

        val netCard = ui.card()
        val netSection = ui.collapsible("本机网络地址", false)
        localNetworkText = ui.text("读取中…", R.dimen.nyc_text_small, R.color.nyc_text_muted).apply {
            typeface = Typeface.MONOSPACE
        }
        netSection.body.addView(localNetworkText)
        netCard.body.addView(netSection)
        col.addView(netCard.root, ui.cardParams())

        val logCard = ui.card("连接日志", "只在本机内存里")
        val logBox = ui.logBox("最近记录")
        logBox.addHeaderAction(LogBoxActions.VIEW_ALL_TEXT) { showLogPage() }
        logBox.addHeaderAction(LogBoxActions.CLEAR_TEXT) { clearConnectLog() }
        logBoxes.add(logBox)
        logCard.body.addView(logBox.view)
        logCard.body.addView(ui.hint(LogBoxActions.CLEAR_NOTE))
        col.addView(logCard.root, ui.cardParams())
        return scroll
    }

    // ---------- 被控端（NYCD-191） ----------

    /** 用户点「允许被控 / 断开被控」：状态机决定这一步做什么，界面不自己猜。 */
    private fun onControlledPrimary() {
        when (hostEngine.snapshot().state) {
            HostUiController.State.IDLE -> beginHostAllowed()
            HostUiController.State.WAITING, HostUiController.State.CONTROLLING -> {
                note("被控：用户断开")
                hostEngine.stopByUser()
            }
            else -> Unit
        }
    }

    /**
     * 启动被控前的三道闸：配对码/端口合法 → 通知权限（不阻塞）→ 屏幕录制授权（需要时）。
     *
     * 缺权限时一律**把原因写在按钮下面**并留在本页，不静默失败，也不假装已经启动。
     */
    private fun beginHostAllowed() {
        val portText = controlledPortInput.text?.toString().orEmpty()
        val codeText = controlledPairCodeInput.text?.toString().orEmpty()
        val block = HostUiController.startBlock(codeText, portText)
        if (block != null) {
            controlledNotice.text = block
            controlledNotice.visibility = View.VISIBLE
            renderControlled()
            return
        }
        val port = portText.trim().toInt()
        requestNotificationPermission()

        if (hostEngine.needsProjectionConsent()) {
            if (!hostEngine.requestConsent()) return
            pendingHostStart = port to codeText
            val manager = getSystemService(MediaProjectionManager::class.java)
            if (manager == null) {
                pendingHostStart = null
                hostEngine.onProjectionResult(RESULT_CANCELED, null)
                return
            }
            try {
                // 要看请求的范围：Android 14+ 不带 config 的对话框默认选「单个应用」（NYCD-197）。
                val request = ScreenCaptureConsent.request(manager)
                captureScope = request.scope
                startActivityForResult(request.intent, REQ_MEDIA_PROJECTION)
            } catch (e: Exception) {
                pendingHostStart = null
                captureScope = null
                hostEngine.onProjectionResult(RESULT_CANCELED, null)
                note("被控：打不开屏幕录制授权（${e.message}）")
            }
            return
        }

        hostEngine.start(
            port,
            codeText,
            hostMediaCameraAllowed(),
            hostMediaMicAllowed(),
            cameraSupported = AndroidFrameSource.CAMERA_SUPPORTED,
            audioSupported = AndroidFrameSource.AUDIO_SUPPORTED,
        )
        note("被控：开始监听端口 $port")
    }

    // 被控端媒体授权恒定开启（用户 2026-12-10：「摄像头、麦克风和输入三项全部默认开启。
    // 不设置关闭选项，如果我需要的话会要求你重新设置。」）。旧版本写进 prefs 的
    // `media_allow_*` 一律不再读 —— 留着读会让升级上来的机器继续按旧值拒绝。
    private fun hostMediaCameraAllowed(): Boolean = true

    private fun hostMediaMicAllowed(): Boolean = true

    /**
     * 被控三态的唯一文案与颜色：底部状态条「被控」段、被控页按钮与说明都从这里取。
     *
     * `::hostEngine.isInitialized` 这道闸是必须的：`renderStatus()` 在页面建好之后就会跑，
     * 而引擎在 `onCreate` 里才赋值 —— 少这一道，任何更早的一次刷新就是
     * `UninitializedPropertyAccessException`（原来的 `hostStatusShort()` 里就有这道闸）。
     */
    private fun hostBadgeState(): Pair<String, AppShell.Tone> {
        if (!::hostEngine.isInitialized) return "未开启" to AppShell.Tone.NEUTRAL
        return when (hostEngine.snapshot().state) {
            HostUiController.State.WAITING -> "等待连接" to AppShell.Tone.PRIMARY
            HostUiController.State.CONTROLLING -> "被控中" to AppShell.Tone.SUCCESS
            HostUiController.State.STOPPING -> "正在断开" to AppShell.Tone.PRIMARY
            HostUiController.State.CONSENT -> "等授权" to AppShell.Tone.PRIMARY
            HostUiController.State.IDLE -> "未开启" to AppShell.Tone.NEUTRAL
        }
    }

    private fun renderControlled() {
        if (!::controlledStartButton.isInitialized ||
            !::controlledSessionHint.isInitialized ||
            !::controlledNotificationAction.isInitialized
        ) {
            return
        }
        val snapshot = hostEngine.snapshot()

        // 断开即失效：下一次「允许被控」必须是**新**配对码，否则旧码在用户以为已断开之后
        // 仍然能开门（这是"授权只在本机、本进程生命周期内有效"的执行点）。
        // 先记下新状态再改文本框：setText 会同步触发 afterTextChanged → renderControlled，
        // 如果状态还没落账，这个分支会在重入时再次成立，一直递归到 StackOverflow（模拟机实测）。
        val previousState = renderedHostState
        renderedHostState = snapshot.state
        if (previousState != null &&
            previousState != HostUiController.State.IDLE &&
            snapshot.state == HostUiController.State.IDLE
        ) {
            controlledPairCodeInput.setText(HostPairCode.generate())
            // 会话结束就没有「当前」范围了；下一次授权会重新记。
            captureScope = null
        }

        val locked = snapshot.state != HostUiController.State.IDLE
        controlledPortInput.isEnabled = !locked
        controlledPairCodeInput.isEnabled = !locked
        snapshot.activePairCode?.let { active ->
            if (controlledPairCodeInput.text?.toString() != active) {
                controlledPairCodeInput.setText(active)
            }
        }
        if (!locked && controlledPairCodeInput.text.isNullOrBlank()) {
            controlledPairCodeInput.setText(HostPairCode.generate())
        }
        controlledFingerprint.text = snapshot.fingerprintHex.ifEmpty {
            "读取中…（首次启动会生成一张自签证书）"
        }

        // 红绿灯：灰=未监听、黄=监听等待（含等系统授权）、绿=已连接、红=失败或正在收尾。
        // 用起来只有一处赋值，判据只有这一份 —— 灯的更新时间与按钮在同一次 renderControlled 里，
        // 所以两者不可能各说一件事（用户 2026-12-18 的"不重复造状态"）。
        if (::controlledLampLabel.isInitialized) {
            val failed = snapshot.state == HostUiController.State.IDLE && snapshot.failure != null
            controlledLampLabel.text = when {
                failed -> HostTexts.LAMP_FAILED
                else -> HostTexts.lampLabel(snapshot)
            }
            (controlledLampDot.background?.mutate() as? GradientDrawable)?.setColor(lampColor(snapshot, failed))
        }

        controlledStartButton.text = HostTexts.buttonLabel(snapshot)
        // 读屏要按得懂（人审 finding 4）：三态按钮只换颜色与字，得有人把"这次按下去发生什么"说出来。
        controlledStartButton.contentDescription = HostTexts.buttonDescription(snapshot)
        // 同一个控件换色换字（蓝 → 红 → 绿）：三处各建一颗按钮的话，任何一处漏判都会同时出现两个主操作。
        ui.restyleButton(controlledStartButton, hostButtonKind(snapshot))
        controlledStartButton.isEnabled = hostButtonEnabled()
        controlledStartButton.alpha = if (controlledStartButton.isEnabled) 1f else 0.5f

        // 两种模式的"按钮为什么灰"都在这里给，与启动闸门同一句话，不另写一套。
        val reason = when {
            controlledMode == ConnectScreen.Mode.DIRECT && snapshot.state == HostUiController.State.IDLE ->
                HostUiController.startBlock(
                    controlledPairCodeInput.text?.toString().orEmpty(),
                    controlledPortInput.text?.toString().orEmpty(),
                )
            controlledMode == ConnectScreen.Mode.DIRECT -> snapshot.failure
            snapshot.state == HostUiController.State.IDLE -> signalingStartBlock(snapshot)
            else -> (hostRegistrationState as? HostRegistration.State.Refused)?.let {
                "注册被拒（${it.code}）：${it.reason}"
            } ?: snapshot.failure
        }
        controlledNotice.text = reason ?: ""
        controlledNotice.visibility = if (reason == null) View.GONE else View.VISIBLE

        if (::controlledRegistrationLine.isInitialized) {
            controlledRegistrationLine.text = hostRegistrationText()
        }

        controlledSessionHint.text = buildString {
            // 三态按钮的说明放在最前：它回答"再点一次会发生什么"，其余三行是环境/权限条件。
            append(HostTexts.listenHint(snapshot)).append("\n")
            // 捕获范围跟着「允许被控」那颗按钮走（NYCD-197）：Android 14 的系统对话框默认
            // 只录一个 App，主控端看到的是「连上了但画面不动」。它原来在被控页顶部那行
            // 「状态：…」里；那行的状态词已删（归底部状态条），范围这一条留在这里。
            CaptureScope.scopeLine(captureScope)?.let { append(it).append('\n') }
            hostEngine.inputUnavailableReason()?.let { append("输入：").append(it).append("\n") }
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU &&
                checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) !=
                PackageManager.PERMISSION_GRANTED
            ) {
                append("通知权限未开：断开入口只在 App 内可见（通知栏没有「点按断开」）。")
            }
        }.trim()
        controlledSessionHint.visibility =
            if (controlledSessionHint.text.isNullOrEmpty()) View.GONE else View.VISIBLE

        syncHostRegistration(snapshot)
    }

    /**
     * 信令模式的启动闸门：注册对象是「服务器 + 配对码 + 会话证书」，缺一条都不许开始。
     *
     * 与直连模式分开是因为两者缺的东西不同：直连只缺端口/码，信令还缺一台**带 pin** 的服务器
     * （没有 pin 的条目可以存，但不能拿来注册 —— 那等于把配对码入口交给陌生人）。
     */
    private fun signalingStartBlock(snapshot: HostUiController.Snapshot): String? {
        if (controlledMode != ConnectScreen.Mode.SIGNALING) return null
        val server = serverBook.selectedServer()
        if (server == null) return "先在下面的「信令服务器」下拉里选一台（或点「添加」）"
        if (server.pin.isNullOrBlank()) return "这台服务器还没有 pin：先核对并保存它的证书指纹"
        if (snapshot.state == HostUiController.State.IDLE) {
            return HostUiController.startBlock(
                controlledPairCodeInput.text?.toString().orEmpty(),
                controlledPortInput.text?.toString().orEmpty(),
            )
        }
        return null
    }

    /** 会话监听起来之后才注册；断开、切回直连、进程退出一律撤掉，不留一条幽灵注册。 */
    private fun syncHostRegistration(snapshot: HostUiController.Snapshot) {
        val active = snapshot.state == HostUiController.State.WAITING ||
            snapshot.state == HostUiController.State.CONTROLLING
        val server = serverBook.selectedServer()
        val port = snapshot.listeningPort
        if (controlledMode != ConnectScreen.Mode.SIGNALING || !active || server == null || port == null) {
            if (hostRegistrationKey != null) {
                hostRegistrationKey = null
                hostRegistration.stop()
                hostRegistrationState = HostRegistration.State.Stopped
            }
            return
        }
        val code = snapshot.activePairCode ?: controlledPairCodeInput.text?.toString().orEmpty()
        val key = server.addr + "|" + port + "|" + code
        if (hostRegistrationKey == key) return
        hostRegistrationKey = key
        runCatching {
            hostRegistration.start(
                HostRegistration.Request(
                    server = server,
                    pairCode = code,
                    listenPort = port,
                    sessionPin = snapshot.fingerprintHex.takeIf { it.isNotEmpty() },
                    // 192 报 camera=0、音频无 AAC，所以只报真的交付了的两条。
                    capabilities = listOf("input", "video"),
                ),
            )
        }.onFailure {
            hostRegistrationState = HostRegistration.State.Refused(
                server.addr,
                "REGISTRATION_ERROR",
                it.message ?: it.javaClass.simpleName,
            )
        }
    }

    private fun hostRegistrationText(): String = when (val state = hostRegistrationState) {
        is HostRegistration.State.Idle ->
            if (controlledMode == ConnectScreen.Mode.SIGNALING) {
                "注册状态：未开始（点「允许被控」并等监听起来后自动注册）"
            } else {
                "注册状态：未开始"
            }
        is HostRegistration.State.Stopped -> "注册状态：已停止"
        is HostRegistration.State.Connecting ->
            "注册中：${state.server}（第 ${state.attempt} 次）"
        is HostRegistration.State.Online -> buildString {
            append("已注册：").append(state.server)
            append("\n配对码：").append(state.pairCode)
            if (state.addresses.isNotEmpty()) {
                append("\n地址：").append(state.addresses.joinToString("、"))
            }
            state.note?.let { append("\n").append(it) }
        }
        is HostRegistration.State.Reconnecting ->
            "重连中（第 ${state.attempt} 次，${state.retryInMs}ms 后重试）：${state.reason}"
        is HostRegistration.State.Refused ->
            "注册被拒（${state.code}）：${state.reason}"
    }

    /** 三态按钮的色调：未监听=主色（蓝）、等待中=危险（红）、有连接=成功（绿）。 */
    /**
     * 连接红绿灯那一行（用户 2026-12-18）：与三态按钮读**同一个** snapshot.state，只换颜色与说法。
     *
     * 放在按钮上面而不是页头：它说的是"这一次监听现在处于什么相位"，与那颗按钮是一件事。
     * 单独一个函数而不是在 buildControlledPage 里内联：那一页本就够长（detekt 的圈复杂度
     * 盯着它），控件装配搬出来之后两边都更好读。
     */
    private fun controlledLampRow(): View {
        val row = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        controlledLampDot = View(this).apply {
            layoutParams = LinearLayout.LayoutParams(dp(10), dp(10))
            background = GradientDrawable().apply {
                shape = GradientDrawable.OVAL
                setColor(ui.color(R.color.nyc_text_weak))
            }
        }
        controlledLampLabel = ui.hint(HostTexts.LAMP_IDLE)
        row.addView(controlledLampDot)
        row.addView(
            controlledLampLabel,
            LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.WRAP_CONTENT,
            ).apply { leftMargin = dp(6) },
        )
        return row
    }

    /** 灯的四种颜色：灰（未监听）/ 黄（等待）/ 绿（已连接）/ 红（失败或正在收尾）。 */
    private fun lampColor(snapshot: HostUiController.Snapshot, failed: Boolean): Int = when {
        failed -> ui.color(R.color.nyc_danger)
        snapshot.state == HostUiController.State.IDLE -> ui.color(R.color.nyc_text_weak)
        snapshot.state == HostUiController.State.WAITING ||
            snapshot.state == HostUiController.State.CONSENT -> ui.color(R.color.nyc_warning)
        snapshot.state == HostUiController.State.CONTROLLING -> ui.color(R.color.nyc_success)
        else -> ui.color(R.color.nyc_danger)
    }

    private fun hostButtonKind(snapshot: HostUiController.Snapshot): Ui.Kind = when (snapshot.state) {
        HostUiController.State.IDLE -> Ui.Kind.PRIMARY
        HostUiController.State.WAITING -> Ui.Kind.DANGER
        HostUiController.State.CONTROLLING -> Ui.Kind.SUCCESS
        HostUiController.State.CONSENT, HostUiController.State.STOPPING -> Ui.Kind.SECONDARY
    }

    private fun hostButtonEnabled(): Boolean {
        val snapshot = hostEngine.snapshot()
        return when (snapshot.state) {
            HostUiController.State.IDLE ->
                signalingStartBlock(snapshot) == null &&
                    HostUiController.startBlock(
                        controlledPairCodeInput.text?.toString().orEmpty(),
                        controlledPortInput.text?.toString().orEmpty(),
                    ) == null
            HostUiController.State.WAITING, HostUiController.State.CONTROLLING ->
                signalingStartBlock(snapshot) == null
            else -> false
        }
    }

    /**
     * 设置页（NYCD-186 收口）：**只留「通用」**，第一张卡是「设备信息」。
     *
     * 用户 2026-12-08 原话：三张角色卡「连同内容整张删除」—— 不是折叠、不是灰掉。
     * 它们的内容现在在各自的页面上就地：信令服务器/直连目标在主控页的下拉 + 三按钮，
     * 连接历史在主控页与（未实现的）被控页，设备信息只在这里出现一次。
     *
     * 行与分组的清单来自 [SettingsCatalog]（断言钉住「旧 id 不在清单里」与「三张卡不存在」），
     * 这里只负责摆。
     */
    private fun buildSettingsPage(): View {
        val scroll = ui.page()
        val col = ui.column(scroll)
        // 页名只在顶栏说一次（同主控页）。
        settingsValues = mutableMapOf()

        fun section(card: Ui.Card, title: String) {
            card.body.addView(
                ui.text(title, R.dimen.nyc_text_small, R.color.nyc_text_muted).apply {
                    setTypeface(Typeface.DEFAULT_BOLD)
                    setPadding(0, dp(12), 0, dp(2))
                },
            )
        }

        // ① 设备信息（通用组的第一张卡）：设备 ID / 指纹两行可复制 + 一行身份状态。
        // 只读：私钥在 AndroidKeyStore 里，这一页不提供任何修改入口。
        val deviceCard = ui.card(SettingsCatalog.item(SettingsCatalog.GENERAL_DEVICE_INFO)?.title ?: "设备信息")
        settingsDeviceIdRow = ui.row("读取中…", "被控端在会话里用它认出这台手机")
        settingsFingerprintRow = ui.row("读取中…", "设备公钥的缩写；身份变了会被对端拒绝")
        settingsIdentityStatus = ui.hint("")
        deviceCard.body.addView(settingsDeviceIdRow.row)
        deviceCard.body.addView(settingsFingerprintRow.row)
        deviceCard.body.addView(settingsIdentityStatus)
        col.addView(deviceCard.root, ui.cardParams())

        // ② 通用：安全与身份 / 媒体 / 远程解锁服务 / 外观与操作 / 诊断 / 关于。
        // 「启动」段删掉了（NYCD-186 简化）：Android 端没有开机自启、也没有最小化到托盘，
        // 那一段只是一句自述，既不能点、也改变不了任何东西。
        //
        // 2026-12-18 桌面端加了「开机自启 + 监听自启」两个开关，Android **不跟着加**，两条理由都是
        // 平台事实、不是没做完（用户 2026-12-18 的原话是「不要硬塞」）：
        //   * 开机自启：要 BOOT_COMPLETED 广播 + 国内 ROM（本机就是 MIUI）默认禁止自启，
        //     用户还得在系统设置里手动放行——App 内的开关写不了那个许可，做了也只是假开关；
        //   * 监听自启：每次开始监听都必须拿到屏幕录制授权（beginHostAllowed 里的
        //     REQ_MEDIA_PROJECTION，Android 14+ 每次会话都会重新询问），
        //     也就是「启动即监听」必然停在系统对话框上等用户点一下，叫「自启」是骗人。
        val general = ui.card(SettingsCatalog.Group.GENERAL.title)
        col.addView(general.root, ui.cardParams())

        section(general, SettingsCatalog.IDENTITY)
        sessionPinInput = ui.field(
            general.body,
            "会话 pin（被控端证书 SPKI SHA-256，64 位 hex）",
            "来自端点配置；留空则由 lookup 下发的身份兜底",
        )
        general.body.addView(settingsAction(SettingsCatalog.GENERAL_CLEAR_SESSION_PIN, "清除") {
            clearSavedSessionPin(notify = true)
            refreshSettings()
        })
        general.body.addView(settingsAction(SettingsCatalog.GENERAL_CLEAR_DIRECT, "清除") {
            clearDirectIdentities()
        })
        general.body.addView(settingsAction(SettingsCatalog.GENERAL_CLEAR_TOFU, "清除") { clearTofu() })

        section(general, SettingsCatalog.UNLOCK)
        general.body.addView(settingsRow(SettingsCatalog.GENERAL_UNLOCK, "由被控端提供"))
        val (rememberRow, _) = unlockRememberRow()
        general.body.addView(rememberRow)

        section(general, SettingsCatalog.LOOK)
        val orientationRow = settingsRow(SettingsCatalog.GENERAL_ORIENTATION, "—")
        orientationRow.addView(ui.action("旋转") {
            rotateOrientation()
            refreshSettings()
        })
        orientationRow.addView(ui.action("锁定") {
            toggleOrientationLock()
            refreshSettings()
        })
        general.body.addView(orientationRow)

        val wheelBox = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        wheelBox.addView(ui.label(SettingsCatalog.item(SettingsCatalog.GENERAL_WHEEL)?.title ?: "滚轮灵敏度"))
        settingsWheelLabel = ui.hint("")
        wheelBox.addView(settingsWheelLabel)
        settingsWheelBar = SeekBar(this).apply {
            max = ((TouchGestureTracker.MAX_WHEEL_SENSITIVITY -
                TouchGestureTracker.MIN_WHEEL_SENSITIVITY) * SENSITIVITY_STEPS_PER_UNIT).toInt()
            progress = ((wheelSensitivity - TouchGestureTracker.MIN_WHEEL_SENSITIVITY) *
                SENSITIVITY_STEPS_PER_UNIT).toInt()
            contentDescription = "滚轮灵敏度"
            setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                override fun onProgressChanged(bar: SeekBar?, progress: Int, fromUser: Boolean) {
                    if (fromUser) {
                        setWheelSensitivity(
                            TouchGestureTracker.MIN_WHEEL_SENSITIVITY +
                                progress.toFloat() / SENSITIVITY_STEPS_PER_UNIT,
                        )
                    }
                }

                override fun onStartTrackingTouch(bar: SeekBar?) {}

                override fun onStopTrackingTouch(bar: SeekBar?) {}
            })
        }
        wheelBox.addView(settingsWheelBar)
        wheelBox.addView(ui.hint(SettingsCatalog.item(SettingsCatalog.GENERAL_WHEEL)?.note ?: ""))
        general.body.addView(wheelBox)

        section(general, SettingsCatalog.DIAG)
        val diagRow = settingsRow(SettingsCatalog.GENERAL_DIAG, "—")
        // 界面预览（模拟）从主控页那张「详情」卡搬到这里：联调入口留在诊断下面，
        // 主控页不摆一个用户永远不该点的按钮。
        previewButton = ui.action("界面预览") { attemptConnect(simulated = true) }
        diagRow.addView(previewButton)
        diagRow.addView(ui.action("切换") {
            toggleDiag()
            refreshSettings()
        })
        general.body.addView(diagRow)

        section(general, SettingsCatalog.ABOUT)
        general.body.addView(settingsRow(SettingsCatalog.GENERAL_VERSION, appVersion))
        general.body.addView(settingsRow(SettingsCatalog.GENERAL_BUILD, buildType()))
        general.body.addView(settingsRow(SettingsCatalog.GENERAL_LICENSE, "见仓库根 LICENSE"))

        renderDeviceInfo()
        refreshSettings()
        return scroll
    }

    /** 设置页的一行：标题 + 说明 + 当前值（表里没有的 id 直接报错，漏一行比写错字号更难发现）。 */
    private fun settingsRow(id: String, initial: String): LinearLayout {
        val item = requireNotNull(SettingsCatalog.item(id)) { "设置项未登记：$id" }
        // note 为空 = 只留标题（删掉说明之后不留一条空行：空副标题会撑出一道空洞）。
        val row = ui.row(item.title, item.note.ifBlank { null })
        val value = ui.text(initial, R.dimen.nyc_text_small, R.color.nyc_text_muted)
        row.row.addView(
            value,
            LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            ).apply { marginEnd = dp(2) },
        )
        settingsValues[id] = value
        return row.row
    }

    /** 设置页的一个动作行（清除类）：后果写在行下方的说明里，按钮只写动作。 */
    private fun settingsAction(id: String, actionLabel: String, onClick: () -> Unit): View {
        val item = requireNotNull(SettingsCatalog.item(id)) { "设置项未登记：$id" }
        val row = ui.row(item.title, item.note)
        row.row.addView(ui.action(actionLabel, danger = true) { onClick() })
        return row.row
    }

    /**
     * 整页日志（规格 §4.5）：等宽、可滚动；入口在两个日志盒的标题行。
     *
     * 这一页的出口必须**看得见**（NYCD-196）：标题行最左是页内关闭控件，系统返回落同一处
     * （[handleBack] → [closeLogPage]），两条路都回到打开它的那一页，不会触发退出确认。
     * 它借走的是页面区域而不是浮层，所以没有「点外面关掉」这种形态（见报告）。
     */
    private fun buildLogPage(): View {
        val scroll = ui.page()
        val col = ui.column(scroll)
        val head = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(0, 0, 0, dp(12))
        }
        head.addView(
            ui.action(LogBoxActions.CLOSE_TEXT) { closeLogPage() }.apply {
                contentDescription = LogBoxActions.CLOSE_DESC
            },
        )
        head.addView(
            ui.text(AppShell.LOG_TITLE, R.dimen.nyc_text_page, R.color.nyc_text).apply {
                setTypeface(Typeface.DEFAULT_BOLD)
                setPadding(dp(8), 0, 0, 0)
            },
            LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f),
        )
        // 这里原来挂了一个状态徽标：它没有任何一处更新它，于是永远写着初值「未连接」——
        // 一个**过期**的状态标识比没有更糟（2026-12-13 随徽标一起去掉）。
        col.addView(head, ui.matchWrap())
        val card = ui.card("连接日志", "只在本机内存里")
        val box = ScrollView(this).apply {
            setBackgroundColor(ui.color(R.color.nyc_log_bg))
        }
        fullLogText = TextView(this).apply {
            setTextSize(TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.nyc_text_small))
            setTextColor(ui.color(R.color.nyc_log_ink))
            typeface = Typeface.MONOSPACE
            setPadding(dp(8), dp(8), dp(8), dp(8))
        }
        box.addView(fullLogText)
        card.body.addView(
            box,
            LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(320)),
        )
        card.body.addView(ui.action("清空日志") {
            clearConnectLog()
        }, ui.matchWrap())
        col.addView(card.root, ui.cardParams())
        return scroll
    }

    /**
     * 日志页：从日志盒的「查看全部」进来。它不改变当前角色，只借走页面区域 ——
     * 所以打开时记下来源页，关闭时回到那里（[closeLogPage]）。
     */
    private fun showLogPage() {
        logReturnPage = currentPage
        for (page in listOf(pageRole, pageController, pageControlled, pageSettings)) {
            page.visibility = View.GONE
        }
        pageLog.visibility = View.VISIBLE
        topBarTitle.text = AppShell.LOG_TITLE
        for ((page, item) in navItems) {
            item.isSelected = false
            navIcons[page]?.setColorFilter(ui.color(R.color.nyc_text_muted), PorterDuff.Mode.SRC_IN)
            (item.tag as? TextView)?.setTextColor(ui.color(R.color.nyc_text_muted))
        }
        refreshLog()
        renderStatus()
    }

    /** 切换页面：页面可见性、顶栏标题、导航选中态与状态条都只在这里改。 */
    internal fun showPage(page: AppShell.Page) {
        if (!::pageHost.isInitialized) return
        currentPage = page
        for ((candidate, view) in mapOf(
            AppShell.Page.ROLE to pageRole,
            AppShell.Page.CONTROLLER to pageController,
            AppShell.Page.CONTROLLED to pageControlled,
            AppShell.Page.SETTINGS to pageSettings,
        )) {
            view.visibility = if (candidate == page) View.VISIBLE else View.GONE
        }
        pageLog.visibility = View.GONE
        topBarTitle.text = page.title
        for ((candidate, item) in navItems) {
            val on = candidate == page
            item.isSelected = on
            navIcons[candidate]?.setColorFilter(
                ui.color(if (on) R.color.nyc_primary else R.color.nyc_text_muted),
                PorterDuff.Mode.SRC_IN,
            )
            (item.tag as? TextView)?.setTextColor(
                ui.color(if (on) R.color.nyc_primary else R.color.nyc_text_muted),
            )
        }
        if (page == AppShell.Page.CONTROLLER || page == AppShell.Page.CONTROLLED) renderScreen()
        if (page == AppShell.Page.SETTINGS) refreshSettings()
        renderStatus()
    }

    internal lateinit var connectStringInput: EditText
    private lateinit var inputHint: TextView
    internal lateinit var serverNotice: TextView
    /** 被控端那一页上的同一行：它读的是**同一份**列表结论（[renderServerRow]）。 */
    internal lateinit var controlledServerDropdown: DropdownPicker

    // ---- ycdesk 页面（规格 §4）用到的控件与状态 ----
    private lateinit var localNetworkText: TextView
    private lateinit var controlledSegmented: Ui.Segmented
    private lateinit var controlledNotice: TextView
    private lateinit var controlledLampDot: View
    private lateinit var controlledLampLabel: TextView
    private lateinit var controlledDirectGroup: LinearLayout
    private lateinit var controlledSignalingGroup: LinearLayout
    private lateinit var controlledRegistrationLine: TextView
    private lateinit var controlledStartButton: TextView
    private lateinit var controlledPortInput: EditText
    private lateinit var controlledPairCodeInput: EditText
    private lateinit var controlledFingerprint: TextView
    private lateinit var controlledSessionHint: TextView
    /** 通知权限被拒时的唯一出路：直接打开本应用的通知设置页。 */
    private lateinit var controlledNotificationAction: TextView

    /** 被控端的进程级编排（Keystore 身份、前台服务、会话、状态机）。 */
    private lateinit var hostEngine: HostEngine
    /** 被控端到信令服务器的注册（NYCD-193）；只在 SIGNALING 模式与会话监听期间运行。 */
    private val hostRegistration = HostRegistration()
    private var hostRegistrationState: HostRegistration.State = HostRegistration.State.Idle
    /** 当前这次注册的输入摘要（服务器|端口|配对码）：同一组参数不重复 start。 */
    private var hostRegistrationKey: String? = null
    /** 等 MediaProjection 系统对话框返回后要继续的启动参数（端口 + 配对码）。 */
    private var pendingHostStart: Pair<Int, String>? = null
    /** 这次授权请求的范围：没有会话时为 null（被控页据此决定写不写「捕获范围」）。 */
    private var captureScope: CaptureScope? = null
    /** 上一次渲染的被控状态：用来在"断开 → 空闲"那一刻换一个配对码。 */
    private var renderedHostState: HostUiController.State? = null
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
    private val connectLog = ConnectLog()
    private val logBoxes = ArrayList<Ui.LogBox>()
    private lateinit var fullLogText: TextView

    /** 设置页每一行的"当前值"视图；刷新只从这里落字（见 [refreshSettings]）。 */
    private lateinit var settingsValues: MutableMap<String, TextView>
    private lateinit var settingsWheelLabel: TextView
    private var settingsWheelBar: SeekBar? = null

    /** 版本号来自构建（gradle 从仓库根 VERSION 推导），状态条右侧就是它。 */
    private val appVersion: String by lazy {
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
                    cameraSupported = AndroidFrameSource.CAMERA_SUPPORTED,
                    audioSupported = AndroidFrameSource.AUDIO_SUPPORTED,
                )
            }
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
    }

    /**
     * 会话页：**画面与输入面合成一块**。
     *
     * z 序自下而上（stage 铺满整个主控区）：
     *
     *   stage（FrameLayout）
     *     ├ videoSurface     —— 按 contain 摆进「画面内容矩形」，黑边留在 stage 底色上
     *     ├ videoPlaceholder —— 首帧前的 PARTIAL 提示（不拦触摸）
     *     ├ inputPad         —— 透明输入面，铺满 stage，几何与视频共用同一个 viewport
     *     ├ statusStrip      —— 顶部细条：画面尺寸/缩放 + 收帧计数（调试读数，默认 GONE）
     *     ├ moreSheet        ┐
     *     ├ detailSheet      │ 四块面板，共用一块几何（[SessionDockLayout.sheet]），
     *     ├ filePanel        │ 同一时刻最多一块可见（[SessionOverlay]）
     *     ├ keyboardPanel    ┘（键盘面板也在这层，但位置由它自己的锚点决定）
     *     ├ mousePanel       —— 浮动鼠标面板（唯一可拖动的一块，位置走 ToolbarAnchor）
     *     ├ dock             —— 常驻底栏：键盘 / 文件 / 鼠标 / 画面 / 详情 / 更多（≤6 槽）
     *     └ droppedOverlay   —— 断线浮层
     *
     * 浮动覆盖层的两条约束：它的测量不参与 stage 的尺寸，所以**不影响**视频内容矩形与黑边；
     * 位置按 stage 的归一化中心算，转屏/换分辨率后重新夹进可视区。
     *
     * 为什么输入面铺满 stage 而不是只铺内容矩形：几何上完全等价（归一化以内容矩形为基准，
     * 黑边里的点夹到边缘），但省掉了「每次几何变化都要同步改输入面 layoutParams」这条
     * 隐形耦合 —— 两块面板时代最容易错的正是这里：视频摆到了内容矩形，输入面却还是全幅。
     *
     * 没有独立的面板框、没有边距：输入面是透明的，画面就在它下面。
     */
    private fun buildSessionPane(): View {
        val matched = ViewGroup.LayoutParams.MATCH_PARENT
        val wrap = ViewGroup.LayoutParams.WRAP_CONTENT

        val stage = FrameLayout(this).apply {
            setBackgroundColor(Color.parseColor("#010409"))
        }
        this.stage = stage
        // 尺寸一变（转屏 / 缩放 / 分辨率变化 / 输入法弹出把 stage 压矮）就重算画面内容矩形，
        // 否则黑边会停在旧比例上；底栏与面板也按新尺寸重摆一次（竖屏贴底、横屏贴右）。
        stage.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ ->
            applyVideoGeometry()
            placeSheet()
            // 鼠标面板仍是归一化锚点：转屏/换尺寸都要按新行程重新夹一次，否则会跑到屏外。
            placeMousePanel()
            // 转屏/分屏之后「可视区」变了：不上报，被控端会继续按旧窗口裁剪，
            // 表现为"转屏后画面还是竖屏那块、旁边空一条"。
            requestViewportReport()
        }

        videoSurface = SurfaceView(this).apply {
            // 主桌面视频保持在媒体 Surface 层；摄像头 TextureView/控制浮窗属于应用窗口层，
            // 必须能覆盖它。仅调 View.bringToFront() 无法改变 SurfaceView 的独立合成层级。
            setZOrderOnTop(false)
            setZOrderMediaOverlay(true)
            layoutParams = FrameLayout.LayoutParams(matched, matched)
        }
        // Surface 可能被系统重建（转屏、切后台回来）。回调里换掉解码器，
        // 否则旧解码器绑在已销毁的 Surface 上，用户看到的是「画面冻在最后一帧」。
        videoSurface.holder.addCallback(object : SurfaceHolder.Callback {
            override fun surfaceCreated(holder: SurfaceHolder) = launchDecoder(holder.surface)
            override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
                // surface 重建（转屏/切后台回来）之后缓冲的钉法要重新落一次：`setFixedSize`
                // 是绑在 Surface 上的，新 Surface 不会继承旧的那一份。
                pinSurfaceBuffer()
            }
            override fun surfaceDestroyed(holder: SurfaceHolder) {
                // 按 surface 身份拆，不按「当前解码器」拆：换 surface 时新的 created 可能
                // 先于旧的 destroyed 投递，无条件关闭会把刚建好的解码器一起拆掉。
                videoPath.onSurfaceGone(holder.surface)
            }
        })
        stage.addView(videoSurface)

        // 光标层：压在视频面上、输入面之下。它不吃触摸（输入面在上面），
        // 所以在哪儿点都还是落在输入面上。
        cursorOverlay = CursorOverlayView(this).apply {
            layoutParams = FrameLayout.LayoutParams(matched, matched)
        }
        stage.addView(cursorOverlay)

        videoPlaceholder = TextView(this).apply {
            // 未连接时就是原文；会话建立后由 updateVideoPlaceholder() 每秒补一行读数。
            text = PARTIAL_HEADER
            textSize = 14f
            gravity = Gravity.CENTER
            setTextColor(Color.parseColor("#D29922"))
            setBackgroundColor(Color.parseColor("#AA010409")) // 半透明压在 Surface 上
            layoutParams = FrameLayout.LayoutParams(matched, matched)
            isClickable = false
        }
        stage.addView(videoPlaceholder)

        // 输入面：透明、无框、无内边距 —— 画面就是它。
        val pad = InputPadView(this).apply {
            layoutParams = FrameLayout.LayoutParams(matched, matched)
            // 无障碍描述：自定义 View 对读屏软件是「空白控件」，加一句人话是必要的；
            // 同时给自动化一个稳定标识（E2E 按 content-desc 找输入面，不靠类型/尺寸猜）。
            contentDescription = "输入采集板"
            isClickable = true
            isFocusable = false
        }
        stage.addView(pad)
        inputPad = pad
        // 摄像头画布不在这里：它是控制页通道卡的一块（见 buildCameraCanvas）。
        // 2026-12-14 之前这里还挂着第二块浮动小窗，两处都能接流，已整段删除。
        // 判定器只认这两个字段：放大到有得挪了吗（双指平移 vs 滚远端页面），
        // 以及位移换算成几格。
        pad.panMode = viewport.isPannable
        pad.wheelSensitivity = wheelSensitivity

        // 倍率读数改住在底栏「画面」槽的小字里（[updateDockStates]）：那一枚既是读数，
        // 也是「点一下回到整幅适应并居中」的入口 —— 于是专门显示倍数的浮动胶囊可以不要了，
        // 画面上又少一块会挡东西的矩形。

        // 顶部状态条：把「真实帧尺寸」和「本地缩放」摆在明面上——这两项是几何验收的对象，
        // 不能只靠目测。做成细条且不拦触摸，压的一般是黑边。
        val strip = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setBackgroundColor(Color.parseColor("#99010409"))
            setPadding(dp(10), dp(2), dp(10), dp(2))
            isClickable = false
            isFocusable = false
        }
        geometryLabel = TextView(this).apply {
            textSize = 11f
            setTextColor(Color.parseColor("#8B949E"))
        }
        videoStats = TextView(this).apply {
            text = ""
            textSize = 11f
            setTextColor(Color.parseColor("#58A6FF"))
            gravity = Gravity.END
            visibility = View.GONE
        }
        strip.addView(geometryLabel, LinearLayout.LayoutParams(0, wrap, 1f))
        strip.addView(videoStats, LinearLayout.LayoutParams(wrap, wrap))
        // 默认 GONE 而不是 INVISIBLE：这条只有调试价值（帧尺寸/缩放倍数/收帧与丢弃计数），
        // 常驻会占掉画面最上面一条、还压着黑边；用户 2026-11-28 要求「取消或隐藏」。
        // 跟手势诊断同一个开关 —— 两者都是「看判定与读数」，没有理由让用户分两处去找。
        // 显隐由 applyDiagReadout() 按「诊断读数」开关（与 debug 的手势开关）决定，
        // 建的时候先收起来，免得建完到应用之间闪一下。
        statusStrip = strip.apply { visibility = View.GONE }

        // 远端控制状态条（锁屏 / 隐私屏，schema_rev 12）：贴在顶部状态条**下面**一行。
        //
        // 为什么必须有这一条：锁屏之后画面会切到 Windows 安全桌面（登录界面），用户容易
        // 把它当成「画面坏了/断线了」。功能 2 之后这张画面**可看也可输入**：可以直接在画面里
        // 输密码，也可以点「远程解锁」让被控端代输。重连不会绕过锁屏（它是 Winlogon 的事实）。
        // 点一下收起：提示条长期压在画面上会挡内容，但它会在下一次状态变化时回来。
        remoteNotice = TextView(this).apply {
            textSize = 11f
            setTextColor(Color.parseColor("#F0F6FC"))
            setPadding(dp(10), dp(4), dp(10), dp(4))
            visibility = View.GONE
            isClickable = true
            isFocusable = true
            contentDescription = "远端锁屏/隐私屏状态（点一下收起这条提示）"
            setOnClickListener {
                remoteControl.dismissBanner()
                applyRemoteControlUi()
            }
        }

        // 顶部竖排：几何状态条 + 远端控制提示。分成一列而不是两块各自绝对定位，
        // 否则提示条出现时会压在状态条上（高度是文字撑出来的，写死 dp 迟早对不齐）。
        val topStack = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = FrameLayout.LayoutParams(matched, wrap).apply { gravity = Gravity.TOP }
            isClickable = false
            isFocusable = false
        }
        topStack.addView(strip, LinearLayout.LayoutParams(matched, wrap))
        topStack.addView(remoteNotice, LinearLayout.LayoutParams(matched, wrap))
        stage.addView(topStack)

        // 「未加密」常驻标识：只在调试明文会话里显示。
        //
        // 为什么必须常驻而不是一条状态文案：状态条那一行会被收帧/坐标等统计整行覆盖，
        // 而来解锁用的那次会话里，用户输入的是 Windows 密码 —— 这条提醒一旦被冲掉，
        // 就等于没有任何人告诉过他「密码正以明文流过去」。
        // 不拦触摸（非 clickable/focusable），否则它会吃掉画面下半部的单指手势。
        unencryptedBadge = TextView(this).apply {
            text = ""
            textSize = 12f
            gravity = Gravity.CENTER
            setTextColor(Color.parseColor("#0D1117"))
            setBackgroundColor(Color.parseColor("#F85149"))
            setPadding(dp(10), dp(3), dp(10), dp(3))
            visibility = View.GONE
            isClickable = false
            isFocusable = false
            contentDescription = "传输未加密提示"
            layoutParams = FrameLayout.LayoutParams(wrap, wrap).apply {
                gravity = Gravity.TOP or Gravity.CENTER_HORIZONTAL
                topMargin = dp(26)
            }
        }
        stage.addView(unencryptedBadge)

        // ---- 面板与底栏（NYCD-142）----
        //
        // z 序（自下而上）：四块面板 → 鼠标面板 → 常驻底栏 → 断线浮层。
        // 底栏在面板之上：它是**常驻**入口，如果会被自己的面板压住，用户就再也关不掉那块面板。
        // 同一时刻只有一块面板可见（[SessionOverlay]），所以「面板互相遮挡」在结构上不存在。
        val more = buildMoreSheet()
        stage.addView(more)
        val detail = buildDetailSheet()
        stage.addView(detail)
        val fileWindow = filePane.buildSheet()
        stage.addView(fileWindow)
        stage.addView(buildKeyboardPanel())

        stage.addView(buildMousePanel())

        // 底栏最后加：它永远是所有面板上面那一块。
        stage.addView(buildDock())

        // 灵敏度滑杆与判定器在这里对齐一次（滑杆随「更多」抽屉一起建好）。
        setWheelSensitivity(loadWheelSensitivity(), persist = false)

        // 断线浮层压在最上层：铺满 stage 并吃掉触摸 —— 会话已经死了，再往关闭的 socket 写
        // 输入只会抛异常；它同时也是「画面为什么停住」的唯一解释。
        droppedOverlay = buildDroppedOverlay()
        stage.addView(droppedOverlay)

        // 进场初始化：诊断开关（跨会话记住）、方向与指针模式的当前值、远端控制行的可用性。
        // 全部走「从状态机推」这一条路，界面不自己攒第二份状态。
        diagReadout = loadDiagReadout()
        applyDiagReadout()
        refreshModeLabel()
        refreshOrientationLabels()
        applyRemoteControlUi()
        updateDockStates()
        return stage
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

    /**
     * 断线浮层：会话死了但界面还停在会话页时，把原因和下一步摆在用户面前。
     *
     * 为什么不用 Toast：Toast 自己会消失，而「画面定格」是一个持续状态，用户需要一个能
     * 反复读的说明。为什么铺满整个 stage：它同时要拦住输入。
     */
    private fun buildDroppedOverlay(): View {
        val panel = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(20), dp(20), dp(20), dp(20))
            background = roundedBox(Color.parseColor("#F0161B22"))
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT,
            ).apply {
                gravity = Gravity.CENTER
                setMargins(dp(20), dp(20), dp(20), dp(20))
            }
        }
        droppedTitle = TextView(this).apply {
            text = "会话已断开"
            textSize = 18f
            setTextColor(Color.parseColor("#F85149"))
        }
        panel.addView(droppedTitle)
        droppedReason = TextView(this).apply {
            textSize = 13f
            setTextColor(Color.parseColor("#C9D1D9"))
            setPadding(0, dp(8), 0, 0)
        }
        panel.addView(droppedReason)
        // 「接下来怎么办」按断线原因分开写（见 SessionDropNotice）：一句通稿在这个产品里
        // 必然至少对一半用户是错的，而错的处置建议比没有建议更贵。
        droppedGuidance = TextView(this).apply {
            textSize = 12f
            setTextColor(Color.parseColor("#8B949E"))
            setPadding(0, dp(10), 0, dp(12))
        }
        panel.addView(droppedGuidance)
        // 用户 2026-12-16：「退回到主控端页面后会自动重连成功」——说明重连本身可用，
        // 只是这张弹窗之前只给「返回连接页」。这里把主按钮换成**立即重连**（原地重拨，
        // 不回到连接页、不重新做信令确认），「返回连接页」降为次要按钮。
        panel.addView(Button(this).apply {
            text = "立即重连"
            isAllCaps = false
            textSize = 14f
            setOnClickListener {
                droppedOverlay.visibility = View.GONE
                attemptConnect(simulated = false)
            }
        })
        panel.addView(Button(this).apply {
            text = "返回连接页"
            isAllCaps = false
            textSize = 13f
            setOnClickListener { leaveSession() }
        })
        return FrameLayout(this).apply {
            setBackgroundColor(Color.parseColor("#CC010409"))
            // 吃掉触摸：会话已死，任何输入都不该再往 socket 里写。
            setOnClickListener { }
            isClickable = true
            addView(panel)
            visibility = View.GONE
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT,
            )
        }
    }

    private fun wireEvents() {
        // 角色卡片与方式按钮的点击监听在创建时各自挂好（它们只改一个值，见 showRole/switchMode）。
        listOf(connectStringInput).forEach { field ->
            field.addTextChangedListener(object : TextWatcher {
                override fun beforeTextChanged(s: CharSequence?, a: Int, b: Int, c: Int) {}
                override fun onTextChanged(s: CharSequence?, a: Int, b: Int, c: Int) {}
                override fun afterTextChanged(s: Editable?) {
                    errorText.visibility = View.GONE
                    renderStatus()
                }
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
                // 边缘跟随是鼠标模式放大态的唯一可达性手段（双指恒滚轮，没有别的手势能挪视口）；
                // 导航模式单指/双指都能直接平移，硬推会和手指抢。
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
            //    `RemoteViewport.applyPan` 自己返回 false，那时双指拖动走滚轮）。
            pad.onPan = { dx, dy ->
                noteLocalTransform("pan")
                val moved = viewport.applyPan(
                    pad.width.toDouble(), pad.height.toDouble(),
                    dx.toDouble(), dy.toDouble(),
                    RemoteViewport.MAX_OVERSCROLL_DP * density,
                )
                // 几何变了，绝对落点的换算基准也就变了：余量与去重基准必须一起作废。
                if (moved) {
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
                // 而「谁发的这一帧」（手势 / 三指轻触 / 锁存）只有这一侧说得清。
                Log.i(
                    "NYCDESK",
                    "gesture_out=button button=" + button + " down=" + down +
                        " double=" + fromDoubleTap + " at=" + x + "," + y,
                )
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

            // 滚轮两条轴共用一条发送路径（协议里是两个字段，管道完全一样）。
            pad.onWheel = wheelHandler(horizontal = false)
            pad.onHWheel = wheelHandler(horizontal = true)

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

    /** 最近一次由被控端回报的服务状态说明（仅用于对话框，不进状态机）。 */
    internal var remoteServiceReason: String = ""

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
            openControlFilePanel()
            return null
        }

        override fun closeFiles(): String? = null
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
        super.onDestroy()
    }

    /** 切角色。界面只记「现在选了谁」，具体摆什么由 [renderScreen] 按 [ConnectScreen.plan] 决定。 */
    /**
     * 切角色：在新骨架里角色由页面表达（主控端页 / 被控端页），所以这就是一次切页。
     *
     * 保留这个入口是因为自动化与 intent 预填只认识「角色」，不该逼它们记页面枚举。
     */
    private fun showRole(role: ConnectScreen.Role) {
        showPage(
            if (role == ConnectScreen.Role.CONTROLLED) AppShell.Page.CONTROLLED else AppShell.Page.CONTROLLER,
        )
    }

    /** 切连接方式。两个方式看到的是两套字段，切换时不需要保住另一套的输入。 */
    private fun switchMode(mode: ConnectScreen.Mode) {
        if (selectedMode == mode) return
        selectedMode = mode
        errorText.visibility = View.GONE
        Log.i("NYCDESK", "mode=" + mode.name)
        renderScreen()
        renderState()
    }

    /**
     * 按「角色 × 方式」摆控件。
     *
     * 判断全部交给 [ConnectScreen.plan]（纯 Kotlin，有表驱动单测）；这里只执行它的结论。
     * 为什么不在界面代码里再写一遍 if：三端要同一套结构，判断散在界面里就必然各自漂移。
     */
    /**
     * 按「方式」摆主控页的控件。
     *
     * 判断全部交给 [ConnectScreen.plan]（纯 Kotlin，有表驱动单测）；这里只执行它的结论。
     * 被控端那一页也在这里刷，因为它同样要按「方式」解释「为什么这一种也不行」。
     */
    private fun renderScreen() {
        val plan = ConnectScreen.plan(
            ConnectScreen.Role.CONTROLLER,
            selectedMode,
            ConnectScreen.Capability.ANDROID,
        )
        modeSegmented.select(if (plan.mode == ConnectScreen.Mode.DIRECT) 0 else 1)
        // 直连没有「地址/端口输入框」可以填了：没选中一台的话，按钮是灰的，理由就写在这一行
        // （灰按钮不写为什么等于让用户自己猜）。
        val directMissingReason = if (plan.mode == ConnectScreen.Mode.DIRECT && directBook.selectedTarget() == null) {
            if (directBook.targets.isEmpty()) DirectTargetListModel.NEED_SAVED else DirectTargetListModel.NEED_SELECTED
        } else {
            null
        }
        modeTagline.text =
            if (directMissingReason == null) plan.mode.tagline else "${plan.mode.tagline} · $directMissingReason"
        directGroup.visibility =
            if (plan.mode == ConnectScreen.Mode.DIRECT) View.VISIBLE else View.GONE
        signalingGroup.visibility =
            if (plan.mode == ConnectScreen.Mode.SIGNALING) View.VISIBLE else View.GONE

        capabilityNotice.text = plan.notice ?: ""
        capabilityNotice.visibility = if (plan.notice == null) View.GONE else View.VISIBLE

        connectButton.text = plan.primaryLabel
        connectButton.isEnabled = plan.primaryEnabled && !busy && !connected && directMissingReason == null
        altButton.text = plan.alt?.label ?: ""
        altButton.visibility = if (plan.alt == null) View.GONE else View.VISIBLE

        if (::controlledSegmented.isInitialized) {
            controlledSegmented.select(if (controlledMode == ConnectScreen.Mode.DIRECT) 0 else 1)
            controlledDirectGroup.visibility =
                if (controlledMode == ConnectScreen.Mode.DIRECT) View.VISIBLE else View.GONE
            controlledSignalingGroup.visibility =
                if (controlledMode == ConnectScreen.Mode.SIGNALING) View.VISIBLE else View.GONE
            // 信令模式的通知/按钮可用性由 renderControlled 统一给（它知道注册状态与服务器 pin）：
            // 两者都在这里再写一次会让「能力已支持」与「这次注册失败」两个结论互相覆盖。
            // 直连这一条的文案/可用性由状态机给（renderControlled 是唯一出口）。
            renderControlled()
        }
        // 详情里的会话 pin 状态、设置页的当前值都从同一份状态推：切页时一起刷，不留旧字。
        refreshSettings()
        renderStatus()
    }

    /**
     * 底部状态条：**连接 <词> · 被控 <词> · 版本**（与桌面端同口径）。
     *
     * 三段都是全局事实，所以任何页面都同时显示两件事：主控这条会话连没连上、本机有没有
     * 在被人控。改前这里是「按页面切换语义」——被控页把左段换成被控词、中段再写一遍
     * 同一句话（`hostStatusShort()`），于是一行里出现两个「等待连接」，而顶栏徽标与页内
     * 徽标又是第三、第四个（2026-12-13 用户：「同一个连接状态标识在三处重复」）。
     */
    private fun renderStatus() {
        val phase = when (lifecycle.phase) {
            SessionLifecycle.Phase.CONNECTING -> ConnectScreen.Phase.CONNECTING
            SessionLifecycle.Phase.LIVE -> ConnectScreen.Phase.CONNECTED
            SessionLifecycle.Phase.DROPPED -> ConnectScreen.Phase.FAILED
            SessionLifecycle.Phase.IDLE ->
                if (::errorText.isInitialized && errorText.visibility == View.VISIBLE) {
                    ConnectScreen.Phase.FAILED
                } else {
                    ConnectScreen.Phase.IDLE
                }
        }
        val tone = AppShell.toneFor(phase)
        if (::statusLeft.isInitialized) {
            statusLeft.text = AppShell.connectLabel(phase)
            statusLeft.setTextColor(toneColor(tone))
        }
        if (::statusMiddle.isInitialized) {
            val (word, hostTone) = hostBadgeState()
            statusMiddle.text = AppShell.controlledLabel(word)
            statusMiddle.setTextColor(toneColor(hostTone))
        }
        if (::statusRight.isInitialized) statusRight.text = appVersion
    }

    /** 语气 → 颜色令牌。徽标、状态条、卡片状态行共用这一处映射。 */
    private fun toneColor(tone: AppShell.Tone): Int = ui.color(
        when (tone) {
            AppShell.Tone.NEUTRAL -> R.color.nyc_text_muted
            AppShell.Tone.PRIMARY -> R.color.nyc_primary
            AppShell.Tone.SUCCESS -> R.color.nyc_success
            AppShell.Tone.DANGER -> R.color.nyc_danger
        },
    )

    internal fun renderState() {
        renderScreen()
        // 断线后仍停在会话页（浮层给出原因与出口）：不能因为 connected=false 就把人踢回
        // 连接页，那样「画面突然消失」正是这次要修的那类体验。
        if (!connected && lifecycle.phase != SessionLifecycle.Phase.DROPPED &&
            ::sessionPane.isInitialized
        ) {
            sessionPane.visibility = View.GONE
            // 控制页同理：它描述的是**这条会话**，会话没了就不该继续占着屏幕。
            if (::controlPane.isInitialized) controlPane.visibility = View.GONE
        }
    }

    // ---------- ycdesk 页面用到的数据装配 ----------

    /** 日志的一行：连接路径、失败原文、设置动作都走这里，界面只按 [ConnectLog] 的结论落字。 */
    /** 连接日志（文件管理页的说明也进这一条时间线）。 */
    internal fun note(text: String) {
        val add = {
            connectLog.add(text)
            refreshLog()
        }
        // 连接线程也会写日志（阶段、握手失败），界面只能在主线程落字。
        if (Looper.myLooper() == Looper.getMainLooper()) add() else runOnUiThread(add)
    }

    private fun refreshLog() {
        val text = connectLog.text()
        // 日志盒只放最近两行（NYCD-196）：「刚刚发生了什么」一眼看到，全程走「查看全部」。
        for (box in logBoxes) box.setText(connectLog.tailText(LogBoxActions.PREVIEW_LINES))
        if (::fullLogText.isInitialized) fullLogText.text = text
    }

    /**
     * 日志盒标题行的「清除」：一键清空界面缓冲。
     *
     * 因为日志本来就不落盘，这里没有二次确认（它不是不可恢复的数据）；边界写在按钮下面的
     * 那一行说明里（[LogBoxActions.CLEAR_NOTE]）。
     */
    private fun clearConnectLog() {
        LogBoxActions.clear(connectLog)
        refreshLog()
        Toast.makeText(this, "已清空日志缓冲", Toast.LENGTH_SHORT).show()
    }

    /** 设置页的当前值：只读状态，不改变任何东西（见 [SettingsCatalog]）。 */
    internal fun refreshSettings() {
        if (!::settingsValues.isInitialized) return
        settingsValues[SettingsCatalog.GENERAL_ORIENTATION]?.text =
            orientationState.rotateLabel + " · " + orientationState.lockLabel(currentDirection())
        settingsValues[SettingsCatalog.GENERAL_WHEEL]?.text =
            String.format(Locale.US, "%.2f×", wheelSensitivity)
        settingsValues[SettingsCatalog.GENERAL_DIAG]?.text = if (diagReadout.on) "开" else "关"
        settingsValues[SettingsCatalog.GENERAL_VERSION]?.text = appVersion
        settingsValues[SettingsCatalog.GENERAL_BUILD]?.text = buildType()
        if (::settingsWheelLabel.isInitialized) {
            settingsWheelLabel.text = String.format(Locale.US, "当前 %.2f×", wheelSensitivity)
        }
    }

    /** debug / release：AGP 8 默认不生成 BuildConfig，所以读 applicationInfo 的 debuggable 位。 */
    private fun buildType(): String =
        if ((applicationInfo.flags and android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE) != 0) {
            "debug"
        } else {
            "release"
        }

    /** 主控端直连的默认端口（设置 → 主控端 → 默认端口）。 */
    internal fun loadDefaultPort(): Int = getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
        .getInt(KEY_DEFAULT_PORT, DEFAULT_DIRECT_PORT)

    /** 设备身份在后台线程读：首次会生成 P-256 密钥，不该拿它卡首帧。 */
    private fun loadDeviceIdentity() {
        Thread {
            val state = try {
                KeystoreIdentityProvider().loadOrCreate()
            } catch (e: Exception) {
                IdentityState.Absent(e.javaClass.simpleName + ": " + (e.message ?: "无详情"))
            }
            runOnUiThread {
                when (state) {
                    is IdentityState.Ready -> {
                        deviceIdentity = state.identity
                        deviceIdentityReason = "不可用"
                    }
                    is IdentityState.Absent -> {
                        deviceIdentity = null
                        deviceIdentityReason = "不可用：" + state.reason
                    }
                }
                applyDeviceIdentity()
            }
        }.start()
    }

    private fun applyDeviceIdentity() {
        // 设备 ID / 指纹只在设置页出现一次（NYCD-186）：主控页与被控页不再各有一张同样的卡。
        renderDeviceInfo()
        refreshSettings()
    }

    /** 本机网络地址：被控端页折叠区里的那一行（IPv4、非回环、网卡已启用）。 */
    private fun loadLocalAddresses() {
        Thread {
            val entries = try {
                NetworkInterface.getNetworkInterfaces().toList().flatMap { iface ->
                    iface.inetAddresses.toList().mapNotNull { addr ->
                        val host = addr.hostAddress ?: return@mapNotNull null
                        if (LocalAddresses.usable(iface.name, host, iface.isUp, addr.isLoopbackAddress)) {
                            LocalAddresses.Entry(iface.name, host)
                        } else {
                            null
                        }
                    }
                }
            } catch (e: Exception) {
                emptyList()
            }
            runOnUiThread {
                if (::localNetworkText.isInitialized) {
                    localNetworkText.text = LocalAddresses.format(entries)
                }
            }
        }.start()
    }

    internal fun copyText(label: String, value: String) {
        val clipboard = getSystemService(CLIPBOARD_SERVICE) as ClipboardManager
        clipboard.setPrimaryClip(ClipData.newPlainText(label, value))
        Toast.makeText(this, "已复制" + label, Toast.LENGTH_SHORT).show()
    }

    /** 清除信令服务器的身份记录：下一次连接重新走首次信任（与直连身份分开）。 */
    private fun clearTofu() {
        val count = tofu.size
        val cleared = getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
            .remove(KEY_TOFU_CORRUPT_BACKUP)
            .putString(KEY_TOFU, TofuStore.encode(emptyMap()))
            .commit()
        if (!cleared) {
            showError("无法持久清除服务器身份记录；为避免重新信任，连接仍保持锁定。")
            return
        }
        tofu = emptyMap()
        tofuStoreCorrupted = false
        Toast.makeText(
            this,
            if (count == 0) "本来就没有记住任何服务器身份" else "已清除 " + count + " 台服务器的身份记录",
            Toast.LENGTH_SHORT,
        ).show()
        note("已清除 " + count + " 台服务器的身份记录")
        renderServerRow()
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

}
