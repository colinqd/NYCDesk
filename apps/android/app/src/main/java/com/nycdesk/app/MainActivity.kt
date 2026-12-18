package com.nycdesk.app

import android.Manifest
import android.app.Activity
import android.app.AlertDialog
import android.content.ClipData
import android.content.ClipboardManager
import android.content.ActivityNotFoundException
import android.content.Intent
import android.net.Uri
import android.content.pm.ActivityInfo
import android.content.pm.PackageManager
import android.content.res.Configuration
import android.graphics.Bitmap
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.Drawable
import android.graphics.drawable.GradientDrawable
import android.graphics.PorterDuff
import android.graphics.drawable.StateListDrawable
import android.os.Build
import android.os.Environment
import android.media.AudioManager
import android.media.projection.MediaProjectionManager
import android.os.Bundle
import android.provider.Settings
import android.os.Handler
import android.os.Looper
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import android.net.NetworkRequest
import android.os.SystemClock
import android.window.OnBackInvokedDispatcher
import android.text.Editable
import android.text.TextUtils
import android.text.TextWatcher
import android.util.Log
import android.util.TypedValue
import android.view.Choreographer
import android.view.Gravity
import android.view.MotionEvent
import android.view.ScaleGestureDetector
import android.view.animation.AccelerateInterpolator
import android.view.animation.DecelerateInterpolator
import android.view.ViewGroup
import android.view.WindowInsets
import android.view.WindowManager
import android.view.WindowInsetsController
import android.view.inputmethod.InputMethodManager
import android.view.Surface
import android.view.SurfaceHolder
import android.view.PixelCopy
import android.view.SurfaceView
import android.view.View
import android.view.ViewConfiguration
import android.widget.Button
import android.widget.CheckBox
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.HorizontalScrollView
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.SeekBar
import android.widget.Switch
import android.widget.TextView
import android.widget.Toast
import com.nycdesk.app.R
import com.nycdesk.app.crypto.DeviceIdentity
import com.nycdesk.app.crypto.IdentityState
import com.nycdesk.app.crypto.KeystoreIdentityProvider
import com.nycdesk.app.crypto.KeystoreUnlockCodec
import com.nycdesk.app.crypto.SharedPrefsSecretSink
import com.nycdesk.app.input.ButtonChange
import com.nycdesk.app.input.AccessibilityInputSink
import com.nycdesk.app.input.ButtonLatch
import com.nycdesk.app.input.InputMapper
import com.nycdesk.app.input.MouseButtons
import com.nycdesk.app.input.ModifierState
import com.nycdesk.app.input.NormalizedPoint
import com.nycdesk.app.input.PointerMotionPlanner
import com.nycdesk.app.input.RemoteKeyLatch
import com.nycdesk.app.input.KeyboardComposer
import com.nycdesk.app.input.TouchGestureTracker
import com.nycdesk.app.input.TextDiffPlanner
import com.nycdesk.app.input.WheelFeel
import com.nycdesk.app.media.AndroidFrameSource
import com.nycdesk.app.media.AndroidHostFrames
import com.nycdesk.app.media.AudioPlaybackWatch
import com.nycdesk.app.media.AudioPlayer
import com.nycdesk.app.media.CameraPlayback
import com.nycdesk.app.media.H264Mp4Recorder
import com.nycdesk.app.media.CameraScreenshotStore
import com.nycdesk.app.media.CaptureScope
import com.nycdesk.app.media.DecoderSlot
import com.nycdesk.app.protocol.ParameterSetCache
import com.nycdesk.app.media.VideoDecoder
import com.nycdesk.app.media.ScreenCaptureConsent
import com.nycdesk.app.media.VideoReceivePath
import com.nycdesk.app.media.VideoSize
import com.nycdesk.app.net.ContentFileSource
import com.nycdesk.app.net.DevTrust
import com.nycdesk.app.net.FileTransferController
import com.nycdesk.app.net.FileTransferSnapshot
import com.nycdesk.app.net.FileTransferText
import com.nycdesk.app.net.FmRemoteOperations
import com.nycdesk.app.net.RemoteDirSnapshot
import com.nycdesk.app.net.RemoteFileBrowser
import com.nycdesk.app.net.SessionFileTransport
import com.nycdesk.app.net.TransferRow
import com.nycdesk.app.net.TransferStage
import com.nycdesk.app.net.EndpointConfig
import com.nycdesk.app.net.ManifestTrust
import com.nycdesk.app.net.ConnectCode
import com.nycdesk.app.net.host.HostEngine
import com.nycdesk.app.net.HostRegistration
import com.nycdesk.app.net.host.HostPairCode
import com.nycdesk.app.net.host.HostSession
import com.nycdesk.app.net.host.HostTexts
import com.nycdesk.app.net.host.HostUiController
import com.nycdesk.app.net.ConnectProgress
import com.nycdesk.app.net.ConnectStage
import com.nycdesk.app.net.ActiveBudget
import com.nycdesk.app.net.LegDeadline
import com.nycdesk.app.net.NatMapping
import com.nycdesk.app.net.P2pChannel
import com.nycdesk.app.net.PunchAddress
import com.nycdesk.app.net.PunchExchange
import com.nycdesk.app.net.PunchPeer
import com.nycdesk.app.net.StunTargets
import com.nycdesk.app.net.StunProbeResult
import com.nycdesk.app.net.RelayEndpoint
import com.nycdesk.app.net.RelayTargets
import com.nycdesk.app.net.ReconnectPath
import com.nycdesk.app.net.ConnectionHistory
import com.nycdesk.app.net.ConnectionHistoryModel
import com.nycdesk.app.net.DirectTargetBook
import com.nycdesk.app.net.DirectTargetListModel
import com.nycdesk.app.net.FirstUseDeclinedException
import com.nycdesk.app.net.ServerBook
import com.nycdesk.app.net.ServerListModel
import com.nycdesk.app.net.ServerPinPolicy
import com.nycdesk.app.net.ServerIdentity
import com.nycdesk.app.net.SignalingTrust
import com.nycdesk.app.net.TlsIdentityChangedException
import com.nycdesk.app.net.TlsPinMismatchException
import com.nycdesk.app.net.TofuStore
import com.nycdesk.app.net.ControllerAuth
import com.nycdesk.app.net.CandidateRouting
import com.nycdesk.app.net.SessionPath
import com.nycdesk.app.net.PinField
import com.nycdesk.app.net.PinHex
import com.nycdesk.app.net.SessionClient
import com.nycdesk.app.net.SessionTransport
import com.nycdesk.app.net.SignalingClient
import com.nycdesk.app.net.TlsPin
import com.nycdesk.app.net.ViewportAck
import com.nycdesk.app.net.TrustKeys
import com.nycdesk.app.net.TrustResolver
import com.nycdesk.app.protocol.Candidate
import com.nycdesk.app.protocol.RemoteDisplay
import com.nycdesk.app.protocol.AudioMsg
import com.nycdesk.app.protocol.RemoteControlInbound
import com.nycdesk.app.protocol.Reply
import com.nycdesk.app.protocol.SessionControlAck
import com.nycdesk.app.session.DiagReadout
import com.nycdesk.app.session.RemoteControlState
import com.nycdesk.app.session.SessionOverlay
import com.nycdesk.app.session.RemoteUnlockState
import com.nycdesk.app.session.MediaKind
import com.nycdesk.app.session.MediaPhase
import com.nycdesk.app.session.MediaSwitch
import com.nycdesk.app.session.MediaSwitches
import com.nycdesk.app.session.ControlLane
import com.nycdesk.app.session.ControlLink
import com.nycdesk.app.session.LanePhase
import com.nycdesk.app.session.SessionControl
import com.nycdesk.app.session.SessionMediaLink
import com.nycdesk.app.session.UnlockGate
import com.nycdesk.app.session.UnlockSecretSettings
import com.nycdesk.app.session.UnlockSecretStore
import com.nycdesk.app.session.SessionForegroundService
import com.nycdesk.app.view.AppShell
import com.nycdesk.app.view.BackPolicy
import com.nycdesk.app.view.CameraCanvasView
import com.nycdesk.app.view.CameraWindowLayout
import com.nycdesk.app.view.CameraWindowPlace
import com.nycdesk.app.view.CameraProblemText
import com.nycdesk.app.view.CameraSurfaceGate
import com.nycdesk.app.view.CameraViewport
import com.nycdesk.app.view.ConnectLog
import com.nycdesk.app.view.ConnectScreen
import com.nycdesk.app.view.ControlPageText
import com.nycdesk.app.view.DeviceInfoModel
import com.nycdesk.app.view.DropdownPicker
import com.nycdesk.app.view.FileManagerView
import com.nycdesk.app.files.FmRemoteSnapshot
import com.nycdesk.app.files.FmRemoteSource
import com.nycdesk.app.files.FmRemoteMutation
import com.nycdesk.app.files.FmRoot
import com.nycdesk.app.files.FsEntry
import com.nycdesk.app.files.fmUsableRoots
import com.nycdesk.app.protocol.FileBrowseMsg
import com.nycdesk.app.view.FormDefaults
import com.nycdesk.app.files.LocalFileStore
import com.nycdesk.app.view.LogBoxActions
import com.nycdesk.app.view.MediaConsent
import com.nycdesk.app.view.EdgeAutoPan
import com.nycdesk.app.view.OrientationState
import com.nycdesk.app.view.RequestedOrientation
import com.nycdesk.app.view.ScreenDirection
import com.nycdesk.app.net.SessionChannel
import com.nycdesk.app.net.SessionRouteKind
import com.nycdesk.app.net.DirectAddress
import com.nycdesk.app.net.DirectLink
import com.nycdesk.app.net.DirectPin
import com.nycdesk.app.net.DirectPinStore
import com.nycdesk.app.net.DirectProbe
import com.nycdesk.app.net.findCause
import com.nycdesk.app.session.ControlSend
import com.nycdesk.app.session.SessionDropNotice
import com.nycdesk.app.session.SessionLifecycle
import com.nycdesk.app.view.FloatingToolbar
import com.nycdesk.app.view.KeyboardPad
import com.nycdesk.app.view.KeyboardPanelView
import com.nycdesk.app.view.KeyboardShelf
import com.nycdesk.app.view.MousePanelView
import com.nycdesk.app.view.InputPadView
import com.nycdesk.app.view.PARTIAL_HEADER
import com.nycdesk.app.view.DockRect
import com.nycdesk.app.view.RemoteViewport
import com.nycdesk.app.view.RenderRect
import com.nycdesk.app.view.VideoGeometry
import com.nycdesk.app.view.SessionDock
import com.nycdesk.app.view.SessionDockLayout
import com.nycdesk.app.view.UiPalette
import com.nycdesk.app.view.CropPolicy
import com.nycdesk.app.net.CursorChannel
import com.nycdesk.app.view.CursorOverlayView
import com.nycdesk.app.view.LinkRate
import com.nycdesk.app.view.LocalAddresses
import com.nycdesk.app.view.SettingsCatalog
import com.nycdesk.app.view.Ui
import com.nycdesk.app.view.ViewportMode
import com.nycdesk.app.view.ViewportReport
import com.nycdesk.app.view.SessionInfoState
import com.nycdesk.app.view.SessionInfoText
import com.nycdesk.app.view.ViewportReportGate
import com.nycdesk.app.view.report
import com.nycdesk.app.view.ToolbarAnchor
import com.nycdesk.app.view.VideoDiagSnapshot
import com.nycdesk.app.view.renderSummaryText
import com.nycdesk.app.view.videoPlaceholderText
import java.io.File
import java.io.IOException
import java.net.NetworkInterface
import java.util.Locale
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors
import kotlin.math.hypot
import kotlin.math.roundToInt

private const val TAG = "NycDeskMain"

/**
 * 等主线程把几何落地的最长时间。
 *
 * 解码线程在上屏前同步等这一下（见 `onFrameAboutToPresent`），为的是「新帧与新矩形同一帧
 * 生效」。等不到就先上屏、下一帧再补：宁可差一帧，也不许把解码线程卡住。
 */
private const val FRAME_SYNC_TIMEOUT_MS = 20L

/**
 * ack 暂存的几何最多等多久的帧。
 *
 * 为什么需要这条兜底：`viewport_ack` 与它描述的那一帧在**同一条 TCP 流**上，而帧是先生成的
 * （宿主先编码、主循环随后发 ack），所以到达顺序不保证 —— 实测 5 次平移里 2 次是帧先到。
 * 帧先到时没有画面能和 ack 配对，几何只能等下一帧；若桌面恰好静止，下一帧可能一秒才来。
 * 40ms ≈ 1.2 帧（30fps）：等到就是一帧内的无缝替换，等不到就按 ack 落地（最多差一帧画面）。
 */
private const val FRAME_OFFER_DEADLINE_MS = 40L

/** 松手后最多等这么久把 smooth_out 打出来（缺的段写 -1，便于区分「慢」与「没发生」）。 */
private const val SMOOTHNESS_REPORT_GRACE_MS = 700L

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
private const val AUTO_RECONNECT_MAX = 3

/** 同一波触发（回前台 + 网络监听注册补发）的去重窗口：窗口内只有第一条排进退避链。 */
private const val RECONNECT_DEDUP_MS = 2000L

class MainActivity : Activity() {
    // 角色与连接方式：界面只改这两个值，摆什么由 ConnectScreen.plan() 决定。
    // 角色现在由当前页决定（主控端 / 被控端两页各一份），不再是同一屏上的两张卡片。
    private val selectedRole: ConnectScreen.Role
        get() = if (currentPage == AppShell.Page.CONTROLLED) {
            ConnectScreen.Role.CONTROLLED
        } else {
            ConnectScreen.Role.CONTROLLER
        }
    private var selectedMode = ConnectScreen.Mode.SIGNALING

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
    private lateinit var directDropdown: DropdownPicker
    private lateinit var directCodeInput: EditText

    /**
     * 端点摘要（来源 / 这次用的身份 / 地址）。它以前长在「详情」卡里，现在只在连接开始时
     * 写进连接日志 —— 用户找「到底连的是哪台、身份从哪来」时看的那一处。
     */
    private var endpointSummary: String = ""

    /**
     * 会话通道的服务端 pin（被控端叶子证书 SPKI）。
     *
     * 与信令那条 pin 分开是刻意的：生产里信令服务器与被控端各一张证书，合成一个输入框
     * 就只能覆盖其中一跳，而缺的那一跳正是媒体与键鼠所在的通道。
     */
    private lateinit var sessionPinInput: EditText
    private lateinit var connectButton: TextView
    private lateinit var previewButton: TextView
    private lateinit var errorText: TextView
    /** 连接中/失败时的那一行：这一级叫什么、连的是谁。见 [ConnectProgress]。 */
    private lateinit var connectStatus: TextView

    /** 失败时停在哪一级；成功/重连时重置。 */
    private var connectStage: ConnectStage = ConnectStage.PREPARE

    /**
     * 直连身份（每 `host:port` 一条 pin）。落盘在 SharedPreferences 的 `direct_pins`。
     *
     * lazy 而不是 onCreate 里赋值：`getSharedPreferences` 在 attach 之后才可用，
     * 而字段初始化早于 onCreate。
     */
    private val directPins: DirectPinStore by lazy {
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
    private val connectFactory = object : DirectLink.ConnectionFactory {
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
    private lateinit var sessionPane: View
    private lateinit var sessionMeta: TextView
    /// 常驻的「未加密」标识（仅调试明文会话可见，见 connectSessionChannel）。
    private lateinit var unencryptedBadge: TextView
    /// 画面 + 输入面合成一体的舞台：既是显示区，也是触摸面。
    private lateinit var stage: FrameLayout
    private lateinit var videoSurface: SurfaceView
    private lateinit var videoPlaceholder: TextView
    private lateinit var videoStats: TextView
    private lateinit var geometryLabel: TextView
    /// 顶部状态条（帧尺寸/缩放 + 收帧计数）：**调试读数**，默认整条不占位，跟着诊断开关走。
    private lateinit var statusStrip: LinearLayout
    private lateinit var coordReadout: TextView

    // ---- 底栏 / 抽屉（NYCD-142：重建归类与布局）----
    //
    // 改前是「两条条 + 四块各自记锚点的浮窗」：工具条能拖能收，控制面板、信息面板、文件面板、
    // 输入条各有一个归一化锚点 —— 横竖屏各摆一次就必然互相压。现在只剩**一个**常驻底栏与
    // **一块**面板几何（同一时刻只开一块），见 [SessionDock] 与 [SessionOverlay]。

    /// 常驻底栏本体，以及它的槽位视图（槽位 id → 整块 / 图标 / 小字）。
    private var dock: LinearLayout? = null
    private val dockSlots = LinkedHashMap<String, View>()
    private val dockSlotLabels = LinkedHashMap<String, TextView>()
    private val dockSlotIcons = LinkedHashMap<String, ImageView>()

    /// 底栏在屏幕上的位置（归一化，与鼠标面板同一套 [ToolbarAnchor]）与「正在拖」标志。
    ///
    /// 用户 2026-12-05 的原话是「1页面的菜单栏应该可以随意拖动」。存归一化而不是像素的理由
    /// 与 [FloatingToolbar] 里那条一样：像素只在当次的方向/分辨率里成立，转屏后会跑到屏外。
    /// 落盘（[KEY_DOCK_ANCHOR]）而不是只记在内存：用户挪开它是为了不挡画面，重进会话又跳回
    /// 右下角就等于每次都要重新挪一遍。
    private var dockAnchor: ToolbarAnchor = DOCK_ANCHOR_DEFAULT
    private var dockDragging = false

    /// 摄像头 / 麦克风两个开关的状态（`session/MediaSwitch.kt`，纯 Kotlin + JVM 单测）。
    private val mediaSwitches = MediaSwitches()

    /**
     * 会话控制页的五条通道（COL-267）：默认全关、各自独立、只认回执。
     *
     * 它与 [mediaSwitches] **共用同一份**摄像头/麦克风状态：控制页写着「声音 已开」而进画面后
     * 底栏写着「声音」，就是同一个会话两份真相。画面与文件是本地动作（起解码器 / 开面板），
     * 没有对应的协议消息，由 [controlLink] 落成界面动作。
     */
    private val sessionControl = SessionControl(mediaSwitches)

    /**
     * 摄像头 / 麦克风 / 对方外放的发送端：判据是**会话引用本身**，不是另存的一份「已连接」。
     *
     * 与 [mediaSwitches] 一样由控制页与底栏共用，所以同一个会话在哪个页面点都是同一条结论。
     */
    private val mediaLink = SessionMediaLink { session }
    private lateinit var controlPane: View
    private lateinit var controlMetaText: TextView
    private lateinit var controlNotice: TextView
    private val controlTiles = mutableMapOf<ControlLane, LinearLayout>()
    private val controlTileLabels = mutableMapOf<ControlLane, TextView>()
    private val controlTileHints = mutableMapOf<ControlLane, TextView>()

    /** 每一行右侧的系统开关（通道状态只认回执，这里只反映状态）。 */
    private val controlSwitches = mutableMapOf<ControlLane, android.widget.Switch>()

    // 远端目录（schema_rev 30，NYCD-234）：控制页「文件」卡里的浏览区。
    // barButton 返回的是 TextView（自绘圆角按钮），所以这里不能声明成 Button。
    private var remoteBrowser: RemoteFileBrowser? = null

    /** 远端写操作能力层（会话建立时挂上；断开即失效）。 */
    private var fileOps: FmRemoteOperations? = null
    private var remoteDir = RemoteDirSnapshot()
    /// 这一次 SAF 选文件要落到哪个远端目录（"" = 被控端的默认接收目录）。
    private var pendingUploadTarget: String = ""

    /** 视频解码器是否已经为本次会话起过：进画面只在第一次起，退出画面不重建。 */
    private var pictureDecoderStarted = false

    /** `host_audio` 的 seq 是必填回显键；每次请求自增（被控端只拿它对应回执）。 */
    private var hostAudioSeq: Long = 0

    // 被控端外放静音（schema_rev 29）：null = 还没收到过真实状态（界面必须显示"未知"）。
    private var hostAudioMuted: Boolean? = null
    private var hostAudioUnsupported: Boolean = false
    private var hostAudioLastMessage: String = ""

    /**
     * 远端音频的播放器（schema_rev 24）：自己的线程、自己的抖动缓冲。
     *
     * 为什么状态不在这里再存一份：开/关/被拒由 [MediaSwitches.audio] 一处持有（只认被控端的
     * `audio_state`）。这里只管"解码器起来没有"与"每秒真的播出去几帧" —— 后者是 MediaSwitch
     * 显示 "声音 N/s" 的来源，也是"收到包但一点声音没有"唯一能看见的地方。
     */
    private val audioPlayer = AudioPlayer()
    private var audioAscReady = false
    private var audioLastPlayed = 0L

    /// 「开着但没有声音」的判据（三种成因分开说，见 [AudioPlaybackWatch]）。
    private val audioWatch = AudioPlaybackWatch()

    /// 这一轮播放开始的时刻（`elapsedRealtime`；0 = 没在播）。
    private var audioStartedAtMs = 0L

    /// 音频诊断行的节拍计数（每 5 拍打一行，避免每秒刷屏）。
    private var audioDiagTicks = 0

    // ---- 摄像头浮窗（2026-12-14：整个会话唯一一块画布，可拖动/可缩放/位置持久化）----
    //
    // 摄像头是**第二路视频流**（stream_id=1），与桌面共用一条通道但各自组帧。它的解码器与
    // Surface 都独立于桌面那一块：换桌面分辨率/重建桌面解码器不许影响它，反之亦然。
    private lateinit var cameraCanvas: CameraCanvasView

    /** 浮窗外层：标题条 + × / 复位 + 画面。拖动与 pinch 都落在它身上。 */
    private lateinit var cameraWindow: FrameLayout

    /** 浮窗当前位置与宽度（按可视区比例存，见 [CameraWindowLayout]）。 */
    private var cameraWindowPlace = CameraWindowPlace(0f, 0f, 0f)

    /** 画面真实宽高比：窗口高度由它推出，所以缩放不会把画面拉变形。 */
    private var cameraAspect = CameraWindowLayout.DEFAULT_ASPECT

    // ---- 远端桌面（不是摄像头）的截图/录屏：用户 2026-12-15 明确要求的语义 ----
    /** 桌面流的 SPS/PPS：录像的 avcC 要靠它，缺了就是「放不出来」的 MP4。 */
    private val desktopSets = com.nycdesk.app.protocol.ParameterSetCache()
    /** 桌面录屏器（null = 没在录）。 */
    private var screenRecorder: com.nycdesk.app.media.H264Mp4Recorder? = null
    /** 会话期的部分唤醒锁：屏幕熄灭后 CPU 不许睡，否则心跳线程停摆、对端 9s 判死。 */
    private var sessionWakeLock: android.os.PowerManager.WakeLock? = null

    /** 整块会话层（画面页与控制页的父容器）：浮窗挂在这里，两个页面都看得到。 */
    private lateinit var sessionHost: FrameLayout
    private val cameraDecoderSlot = DecoderSlot<VideoDecoder> { decoder -> decoder.close() }

    /**
     * 画布的帧分发口：只交给当前绑着的解码器，不看任何页面/窗口的可见性（NYCD-263）。
     *
     * 改前这里判的是「画面页那块浮动小窗是否可见」，于是「帧到不到画布上」取决于**另一个
     * 页面**上的一个 View；它在控制页上的取值只是一个巧合的布尔值，没有任何东西保证。
     */
    private val cameraPlayback = CameraPlayback(cameraDecoderSlot)
    private var cameraFirstFrame = false
    private var cameraShownFrames = 0L
    private var cameraStartedAtMs = 0L
    private var cameraProblem = ""
    private var cameraLastSize: VideoSize? = null
    private lateinit var cameraTitle: TextView
    private lateinit var cameraRecordButton: TextView
    @Volatile private var cameraRecorder: H264Mp4Recorder? = null
    @Volatile private var cameraRecordingToken: Any? = null

    /// 同一时刻最多一块面板开着；它也是「哪块可见」的唯一来源。
    private var overlay = SessionOverlay.NONE

    /// 三块抽屉（更多 / 详情 / 文件）：共用 [SessionDockLayout.sheet] 这一块几何。
    private var moreSheet: LinearLayout? = null
    private var detailSheet: LinearLayout? = null

    /// 键盘面板（COL-265）：**不**走 [SessionDockLayout.sheet] —— 它有自己的锚点，可拖到任意位置。
    private var keyboardPanel: KeyboardPanelView? = null

    /// 抽屉里每一行的整行视图与「当前值」：状态只从状态机推、只经 [setDockRowValue] 落字。
    private val dockRows = LinkedHashMap<String, View>()
    private val dockRowValues = LinkedHashMap<String, TextView>()

    /// 详情抽屉里的读数（画面 / 链路 / 丢弃 / 目标屏）：1Hz 刷新，**不跟帧走**。
    private var infoText: TextView? = null
    private val infoRate = LinkRate()
    private val infoTicker = Handler(Looper.getMainLooper())

    /// 诊断读数（顶上那条调试读数 + 详情里的连接详情块）：跨会话记住，与哪块面板开着无关。
    private var diagReadout = DiagReadout()

    // 文件传输面板（NYCD-141）：入口是底栏上的「文件」槽，点一次就进面板。
    // 入口必须**一级可见** —— 用户 2026-12-04 的要求原话是「不许藏在菜单里」。
    private var filePanel: LinearLayout? = null
    private var fileRowsContainer: LinearLayout? = null
    private var fileOffersContainer: LinearLayout? = null
    private var fileEmptyHint: TextView? = null
    private var fileTransfer: FileTransferController? = null
    private var fileSnapshot = FileTransferSnapshot()
    /// SAF 选文件后的打开 + 建源在后台线程做：`openFileDescriptor` 是 I/O，主线程碰它就是
    /// 一次 StrictMode 违规（NYCD-100 的同一类病）。
    private val fileIo: ExecutorService = Executors.newSingleThreadExecutor()
    // 被控端设备 id（短指纹显示用）：扫码/配对回包里拿到，断开就清。
    private var peerDeviceId: String? = null
    // COL-86：「发出过 down、还没 up」的远端按键账本。任何中断都靠它判断要不要清空远端。
    private val remoteKeys = RemoteKeyLatch()
    private var diagInfoBlock: LinearLayout? = null

    /// 屏幕方向偏好（自动/强制横/强制竖 + 是否钉住当前）。只在本次会话里有效，不跨启动；
    /// 抽屉里那一行直接显示当前规则。启动一律竖屏见 [snapLaunchToPortrait]。
    private var orientationState: OrientationState = OrientationState()

    /// 冷启动那一下的竖屏请求还没被 [releaseLaunchSnap] 撤销（只在这个窗口里压过传感器）。
    private var launchSnapPending = false

    /// 滚轮灵敏度（0.5–3.0，1.0 = 原始手感）。落盘，滑杆在「更多」抽屉的最后一行。
    private var wheelSensitivity: Float = TouchGestureTracker.DEFAULT_WHEEL_SENSITIVITY

    /// 灵敏度那一行的读数与滑杆（只在「更多」展开时可见）。
    private lateinit var sensitivityLabel: TextView
    private lateinit var sensitivityBar: SeekBar

    /// 远端锁屏 / 隐私屏（schema_rev 12）。
    ///
    /// 状态机单独成类（`session/RemoteControlState.kt`，纯 Kotlin + JVM 单测）：这个功能
    /// 有两处「看起来对」的错法——锁屏后让用户以为断线了、隐私屏降级却报成功——都只有把
    /// 判断从点击回调里挪出来才钉得住。
    private val remoteControl = RemoteControlState()

    /**
     * 远程解锁的界面状态机（`session/RemoteUnlockState.kt`，纯 Kotlin + JVM 单测）。
     *
     * 三者分开是刻意的：锁屏/隐私屏回答「远端现在是不是锁着」，解锁回答「这次口令的结论」，
     * 服务开关回答「被执行端允许执行吗」。混成一个状态，界面就会出现「按钮写着可解锁、
     * 实际服务已停」这种只能靠重连自愈的不一致。
     */
    private val remoteUnlock = RemoteUnlockState()
    private var remoteNotice: TextView? = null

    /**
     * 记住的锁屏密码（功能 1）：密文在 SharedPreferences，密钥在 AndroidKeyStore。
     *
     * 只在「点解锁发出去」到「收到 ack」之间持有这一次的明文（[pendingUnlockPassword]），
     * 收到结论立刻置 null；磁盘上永远只有密文。开关关掉时 [UnlockSecretStore] 自己会清。
     */
    private val unlockSecrets: UnlockSecretStore by lazy {
        UnlockSecretStore(
            KeystoreUnlockCodec(),
            SharedPrefsSecretSink(getSharedPreferences(PREFS_NAME, MODE_PRIVATE)),
        ) {
            getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
                .getBoolean(UnlockSecretSettings.KEY, UnlockSecretSettings.default())
        }
    }

    /** 本次在途解锁的明文，仅用于成功之后写回 Keystore；收到 ack 即清空引用。 */
    private var pendingUnlockPassword: String? = null

    /// 边缘自动平移：当前推力与最近一次指尖上报时刻（手指停住就不推）。
    private var edgePanPush = EdgeAutoPan.Push()
    private var edgePanLastMs = 0L
    private var edgePanScheduled = false
    private var overscrollScheduled = false

    /// 最近一次单指位置（输入面像素，即 stage 坐标）：诊断日志与「按指尖位置重算推力」都要它。
    private var lastTrackX = 0f
    private var lastTrackY = 0f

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
    private lateinit var topBar: View
    private lateinit var bottomNav: View
    private lateinit var statusBar: View
    private lateinit var topBarTitle: TextView
    private lateinit var navItems: LinkedHashMap<AppShell.Page, LinearLayout>
    private lateinit var navIcons: LinkedHashMap<AppShell.Page, ImageView>
    private lateinit var statusLeft: TextView
    private lateinit var statusMiddle: TextView
    private lateinit var statusRight: TextView
    private lateinit var pageHost: FrameLayout

    /// 文件管理全屏页（手机没有独立窗口）：null = 没打开。
    private var fileManagerView: FileManagerView? = null
    private lateinit var pageRole: View
    private lateinit var pageController: View
    private lateinit var pageControlled: View
    private lateinit var pageSettings: View
    private lateinit var pageLog: View
    private var currentPage = AppShell.Page.ROLE

    /** 设计令牌的唯一入口：颜色/尺寸/字号都从这里取，页面里不写十六进制。 */
    private val ui by lazy { Ui(this) }

    /// 画面几何（宽高比 + 本地缩放）：视频视图与输入面共用这一份状态。
    private val viewport = RemoteViewport()

    /// 单指位移 → 远端输入帧的换算（含亚像素误差扩散）。纯 Kotlin，单测覆盖。
    private val planner = PointerMotionPlanner()

    /// 解码器上报的真实画面尺寸；null 表示还没收到（此时按 16:9 摆放）。
    private var remoteVideoSize: VideoSize? = null
    // ---- 可视区上报（schema_rev 22）----
    // 上报的是「可视区在桌面上的位置 + 本机设备上的像素尺寸」，被控端据此裁剪并原生采样。
    /**
     * 上报去重：同一份几何只登记一次（布局 pass 不是"几何变了"的信号，见 [requestViewportReport]）。
     *
     * 这里**没有时间窗**：所有触发点（手势结束 / 转屏 / 窗口尺寸 / 双击缩放 / 会话建立）
     * 都是离散事件，没有任何一条按帧调用它。旧实现的尾沿防抖 300ms 因此不是「合并抖动」，
     * 而是纯粹延迟 —— 每次手势结束都白等 300ms 才去换清晰度（2026-12-02 用户原话
     * 「有明显延迟，不丝滑」）。同一帧内的重复触发由 [viewportReportRunnable] 去重。
     */
    private val viewportReportGate = ViewportReportGate()
    private val viewportHandler = Handler(Looper.getMainLooper())
    private var viewportReportRunnable: Runnable? = null

    // ---- 流畅性取证（`smooth_out` 一行一条手势）----
    //
    // 用户的原话是「有明显延迟，不丝滑」。这句话拆成可测量的四段，全部用同一个时钟
    // （SystemClock.uptimeMillis，与手势事件同一基准）：
    //   release → report  上报真正发出（旧实现这里固定多出 300ms）
    //   release → ack     被控端回话（裁剪算好、IDR 已请求）
    //   release → frame   与新几何配对的**首帧上屏**（用户看到的「变清晰/换区」）
    //   local_frames      拖动/捏合期间本地画面重排了几次（L1 是否在跟手）
    private var gestureReleaseMs = -1L

    /** 上一次用户动画面（捏合/平移/双击）的时刻：静止判据的唯一来源（见 [CropPolicy]）。 */
    private var lastInteractionMs = 0L

    /** 当前上报模式与上一次的理由：只在模式变化时打一行，现场据此对时间轴。 */
    private var viewportMode = ViewportMode.Full
    private var viewportModeReason = "init"
    private var gestureReportMs = -1L
    private var gestureAckMs = -1L
    private var gestureFirstFrameMs = -1L
    private var gestureRole = "none"
    private var gestureLocalUpdates = 0
    private var gestureActive = false
    private var gestureStartMs = 0L
    private var gestureProbeFrames = 0
    private var gestureUiFrames = 0

    /**
     * 手势期间的渲染节拍计数（本端 UI 线程每画一帧 +1）。
     *
     * 为什么用它而不是「按调用次数推」：用户说的「丝滑」就是屏幕上每秒真的换了多少张画。
     * 只数业务回调会把「回调跑了但没合成」也算成流畅，而那种情况下用户看到的还是卡。
     */
    private val frameProbe = object : Choreographer.FrameCallback {
        override fun doFrame(frameTimeNanos: Long) {
            if (!gestureActive) return
            ++gestureProbeFrames
            Choreographer.getInstance().postFrameCallback(this)
        }
    }

    /** 手势期间第一次本地几何变化：开测（幂等）。 */
    private fun noteLocalTransform(role: String) {
        // 一动手就不要裁剪（见 [CropPolicy]）：裁剪态下平移要等一个往返才有新像素。
        onViewportInteraction()
        if (gestureActive) return
        gestureActive = true
        gestureRole = role
        gestureStartMs = SystemClock.uptimeMillis()
        gestureProbeFrames = 0
        Choreographer.getInstance().postFrameCallback(frameProbe)
    }

    /** 松手：记下 0 点，等上报 / ack / 首帧各自补齐后再打一行。 */
    private fun finishGesture() {
        // 静止从松手那一刻起算：手指还按着就谈不上"用户不会再动"。
        lastInteractionMs = SystemClock.uptimeMillis()
        if (!gestureActive) return
        gestureActive = false
        gestureUiFrames = gestureProbeFrames
        gestureReleaseMs = SystemClock.uptimeMillis()
        gestureReportMs = -1L
        gestureAckMs = -1L
        gestureFirstFrameMs = -1L
        // 兜底打点：一条手势必须在日志里留下**一行**，缺的段记 -1。没有这一条，
        // 「某一段没到」与「这条手势根本没发生」在日志上无法区分。
        viewportHandler.postDelayed({ logSmoothness() }, SMOOTHNESS_REPORT_GRACE_MS)
    }

    /** 丢弃这一条手势窗口（几何没变、不上报；没什么可等的）。 */
    private fun resetSmoothnessWindow() {
        gestureReleaseMs = -1L
        gestureReportMs = -1L
        gestureAckMs = -1L
        gestureFirstFrameMs = -1L
        gestureRole = "none"
        gestureLocalUpdates = 0
    }

    /** 最近一次 ack 的一句话说明（面板上直接显示，见 [refreshGeometry]）。 */
    private var lastAckText: String = "未上报"

    /** ack 声明的桌面尺寸：只用于读数里与帧反推值对照（谎报时现场能一眼看出来）。 */
    private var lastAckDesktop: Pair<Int, Int>? = null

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

    /// 鼠标按键锁存（左/中/右，同一时刻只锁一个）。
    ///
    /// 单击/长按只能表达「按一下左键」「按住右键」，而**移动窗口、拖选文本、拖文件**
    /// 都必须「按住左键再移动」，3D 视图旋转/画布拖拽则要「按住中键再移动」；
    /// 单指拖动在这套手势里被刻意定义为「只移动光标」。所以另给显式的锁存开关，
    /// 而不是改拖动语义（改了会让日常移动光标变成拖拽）。
    ///
    /// **唯一真相**：工具条上的锁存键与浮动面板上的三颗按钮都读这一份，
    /// 不存在「面板说按住、工具条说松开」的可能（见 ButtonLatch / MouseButtons）。
    private val mouseButtons = ButtonLatch()

    /// 最近一次上报给远端的归一化坐标。锁存左键时就按这个点按下，避免「按下」与「光标所在处」不一致。
    private var lastPoint = NormalizedPoint(5000, 5000)

    /// 浮动鼠标控制器（画成一只小鼠标）：三颗锁存键 + 中缝滚轮的 ▲/▼ + 全部释放。
    /// 位置与展开态与工具条同一套归一化存储。
    private var mousePanel: MousePanelView? = null
    /// 面板中缝箭头用的滚轮发送器：与手势滚轮是**同一个** handler（同一条 sendWheel、同一份日志）。
    private val verticalWheel: (delta: Int, x: Int, y: Int) -> Unit by lazy { wheelHandler(horizontal = false) }
    private var panelAnchor: ToolbarAnchor = PANEL_ANCHOR_DEFAULT
    private var panelDragging = false
    private var panelWidth = 0
    private var panelHeight = 0

    /// 键盘面板的位置（归一化位置，跨会话记住）。默认底部居中、躲开底栏。
    private var keyboardAnchor: ToolbarAnchor = KeyboardShelf.DEFAULT

    /// 键盘面板与 Activity 之间的接线：只做「把一块文本真的写进 socket」，其余在面板里。
    private val keyboardHost = object : KeyboardPanelView.Host {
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
    /// 只有相对位移能靠「多次短扫」慢慢逼近。切换见 [setInputMode]。
    private var inputMode: PointerMotionPlanner.Mode = PointerMotionPlanner.Mode.Absolute

    /// 粘滞锁存的修饰键（Ctrl/Alt）。软键盘输入与特殊键共用这一份状态，不各算各的，
    /// 否则一边锁着 Ctrl、另一边按掩码 0 发键，远端会把 Ctrl 掐掉。
    private val modifierState = ModifierState()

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

    /**
     * 这条会话实际走上的路由（分流 / 直连 / 中继 / 未设标识），由 [connectSessionChannel] 写。
     *
     * 与 [sessionTransportLabel] 分开：那行是给人看的整句，这里面是**一种状态**，
     * 信息面板与状态条要按同一种状态各自拼句子，不能各判一次（判错一次就多一处谎）。
     */
    private var sessionRouteKind: SessionRouteKind = SessionRouteKind.NO_META

    /**
     * 本次会话实际连的目标（直连候选 `addr:port`，或 `中继 addr:port（中继）`）。
     *
     * 单独一个字段而不是在状态条里现拼 [Candidate]：走中继时候选地址**不是**连上的地址，
     * 状态条上写候选就是在撒谎，而用户排查"为什么这么慢"时第一眼看的就是这一行。
     */
    private var sessionChannelTarget: String = ""

    /**
     * 选路那一步的事实（例如「直连 192.168.110.228:7812 不通 → 中继」）；null = 没发生回落。
     *
     * 与 [sessionRouteKind] 分开：路由说"现在走的是中继"，这条说"为什么不是直连"。
     * 只报前者的时候，用户没法判断是该去查网络还是查配置（NYCD-157 现场就是这样：
     * 面板只写「中继」，而探测明明说过同网段可直连）。
     */
    private var sessionPathNote: String? = null

    /**
     * 本进程里第几次真实连接（0 = 首次）。
     *
     * 用途只有一个：换网/掉线之后的重连，面板必须说清这次走的是**打洞/中继/直连**哪一条、
     * 为什么（[ReconnectPath]）。重连时的 STUN 与打洞**一律重新来一遍** —— NAT 映射换了，
     * 沿用旧映射等于打一个已经不存在的洞。
     */
    private var realConnectAttempts = 0

    /**
     * 打洞那一条腿的事实（NYCD-158）：成功是 `path=udp_punched rtt=…`，失败是
     * `path=udp_fallback stage=… reason=…`。null = 这次没试打洞。
     *
     * 为什么原样保留整行而不是自己拼一句话：那一行里的 stage/reason 是**稳定词**，
     * 用户截图给我就能直接判断该做什么（开服务器 UDP 端口 / 只能走中继 / TLS 没握上）。
     */
    private var sessionUdpLine: String? = null


    /**
     * 会话页必须**持续可见**的未加密标识；null = 这条会话是加密的（没有要提醒的）。
     *
     * 单独一个字段而不是从 [sessionTransportLabel] 里现推：状态条那行会被后续的统计文案
     * 整行覆盖，靠它兜底的提醒等于没有。
     */
    private var sessionBadge: String? = null
    private var session: SessionClient? = null

    /**
     * 本地合成光标（schema_rev 26，NYCD-201）。
     *
     * 为什么光标要由主控端自己画：指针原先只以视频像素存在，视频一旦掉到 3 fps（弱网、
     * 大关键帧）指针就跟着冻住 —— 而输入链其实是通的。现在被控端把「位置/可见性/形状」
     * 单独发过来（≤60 Hz、40–80 B），本端按帧时间戳对齐后自己合成，指针与画面帧率解耦。
     */
    private val cursorChannel = CursorChannel()

    /// 叠在视频面上的光标层（不吃触摸，见 [CursorOverlayView]）。
    private lateinit var cursorOverlay: CursorOverlayView

    /// 上一次打 `cursor_rx` 读数的时刻（每秒一行；只在收到过光标消息时打，不刷屏）。
    private var cursorLogAtMs: Long = 0L

    /** 当前**已上屏**那一帧的 pts（解码器报告，微秒）；还没有帧时为 -1。 */
    @Volatile
    private var lastPresentedPtsUs: Long = -1L

    /**
     * 被控端的「视频几何版本」（最近一条 cursor 的 transform_version）。
     *
     * 它由被控端在解码尺寸/缩放/换屏/DPI 变化时 +1，客户端用它丢弃旧几何下算出来的坐标。
     * 本端只记录"当前这一帧属于哪一版"——一帧上屏时若手里有更新版本的光标，就采纳新版本
     * （见 [CursorChannel.onFramePresented]）；版本号本身不是本端算出来的东西。
     */
    private var cursorTransformVersion: Long = 0L
    private var echoThread: Thread? = null
    /**
     * 画面接收路径：Surface → 解码器 → 帧 → 首帧（见 [VideoReceivePath]）。
     *
     * 为什么不让 Activity 自己攥着解码器：SurfaceView 的 surface 会被系统销毁重建
     * （锁屏、切后台、旋转、分屏），而 MediaCodec 把 surface 记在 configure 那一刻 ——
     * surface 失效它不报错，只把帧渲染到没人显示的地方。谁该建、谁该拆、拆完谁负责让
     * 新解码器自己出画面，都在 [VideoReceivePath] 里（那里有 JVM 用例逐毫秒驱动）。
     */
    private val videoPath = VideoReceivePath<VideoDecoder>(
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
    private var firstFrameRendered = false

    /// 解码器最近一次 `onError` 的原文；null = 没报过错。
    /// 为什么要留着：用户看不到 logcat，而「解码器为什么没起来」只有这句话能回答。
    /// 首帧前它显示在 PARTIAL 占位里，上屏后随占位一起隐藏。
    private var decoderErrorText: String? = null

    /// PARTIAL 占位文案的刷新节拍：**1 秒一次**，不跟帧走。
    ///
    /// 不按帧刷的理由：帧率未知（远端可能 5fps 也可能 60fps），按帧刷会把 UI 线程拖进
    /// 无谓的布局；更要紧的是帧**不来**时按帧刷就永远不更新，而那正是最需要读数的时候。
    private val videoDiagHandler = Handler(Looper.getMainLooper())

    private val videoDiagTick = object : Runnable {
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
    private var lastCameraFrames: Long = 0

    /**
     * 摄像头首帧的等待上限：`Streaming` 只说明被控端答应了，帧到没到是另一件事。
     * 4 秒 = 一个 GOP（摄像头编码器 keyframe_interval=30 @15fps）+ 建解码器的时间。
     */
    private val CAMERA_FIRST_FRAME_MS = 4000L

    /**
     * 会话生命周期状态机：切后台要不要保活、回来该重绘还是报断开、断线后界面显示什么。
     *
     * 纯 Kotlin（[com.nycdesk.app.session.SessionLifecycle]），JVM 单测覆盖；这里只按它返回的
     * 动作去碰 Service / 界面。把判断抽出去的理由见那个类：Android 12+ 从后台起前台服务
     * 会被直接拒绝，所以「什么时候起服务」必须精确到 Activity 还可见的那一刻。
     */
    private val lifecycle = SessionLifecycle()

    /// 本次会话的「host:port」，只用于保活通知的副标题（用户下拉通知要能认出是哪一台）。
    private var sessionEndpoint: String = ""

    /**
     * 这次连接期间 App 退到过后台吗（COL-259）。
     *
     * 它是失败文案里唯一能区分「本端被系统挂起」与「对端没回应」的事实：两者的下一步
     * 完全相反（等在前台重试 vs 去查被控端）。只在这一刻成立，所以每次连接开始时清零。
     */
    private var connectWentBackground = false
    /** 这次运行里是否真的连上过（决定回前台要不要自动重连）。 */
    private var hadSession = false
    /** 用户主动断开（点「断开」/通知栏断开）：置位后不再自动重连。 */
    private var userClosedSession = false
    /** 回前台自动重连的尝试次数（连上就清零）。 */
    private var autoReconnectAttempt = 0
    private val main = android.os.Handler(android.os.Looper.getMainLooper())

    /// 断线浮层：会话死了但界面还停在会话页时，用它明确告诉用户发生了什么、下一步做什么。
    private lateinit var droppedOverlay: View
    private lateinit var droppedTitle: TextView
    private lateinit var droppedReason: TextView
    private lateinit var droppedGuidance: TextView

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

    /// 配置层（内置默认或 endpoint.json）给出的地址。身份（pin）只在配置层描述的就是**这个地址**时
    /// 才跟着它走（见 [configuredSessionPins]）。
    private var configLayerAddr: String? = null

    /// 上次解析/持久化时的端点地址（host:port）。换被控端就是它变了——会话 pin 跟着端点走，
    /// 变了就必须清掉旧 pin，否则用户会看到一条他无法理解的 TLS_PIN_MISMATCH。
    private var lastEndpointAddr: String? = null

    /// 当前输入框里的会话 pin 是否是**自动填进去的**（预填/配置层）。只有自动填的值才会在
    /// 换端点时被清掉；用户当场手敲的新 pin 不动——他刚刚才为这台机器敲进去。
    private var autoSessionPin: String? = null

    /// 本次连接允许使用的配置层会话 pin（只在「当前地址就是配置层地址」时非空）。
    private var sessionPinsForConnect: List<String> = emptyList()

    /** 本次连接尝试用的配对码：只在会话建立（enterRealSession）后才落盘为「上次成功的码」（CON-05）。 */
    private var lastAttemptedPairCode: String? = null

    // 可选 SRP 配对码：仅在被控端开启 --require-code 时提供；走信令的默认路径留空（配对码只做 lookup）。
    // 这是 native/client/main.cpp:536-539 的口径——信令路径与直连 SRP 路径互斥。
    private var srpCode: String? = null

    /// 保存的服务器列表 + 上次选中的那台（方案 §P0「服务器列表 + 首次引导」）。
    private var serverBook: ServerBook.Book = ServerBook.Book(emptyList(), null)

    /// 直连目标列表 + 上次选中的那台（JSON；[DirectTargetBook] 是格式的唯一权威）。
    private var directBook: DirectTargetBook.Book = DirectTargetBook.Book(emptyList(), null)

    /// 连接历史（最多 50 条、最新在前；[ConnectionHistory] 是格式的唯一权威）。
    private var connectionHistory: List<ConnectionHistory.Entry> = emptyList()

    /// 被用户「删除」（忽略）掉的建议值地址：端点配置还给出它，但用户不想再看到它。
    private var ignoredSuggestedAddr: String? = null

    /// 上一次渲染出来的下拉结论：点击回调按它执行（避免点一下就把模型重算一遍）。
    private var serverDropdownModel: ServerListModel.Dropdown? = null
    private var directDropdownModel: DirectTargetListModel.Model? = null

    /// 本机记下的服务器身份（TOFU）。键是 `host:port`，值是第一次见到的 SPKI 指纹。
    ///
    /// 列表里的 pin 是**配置的身份**；这一份是「第一次连上时见到的身份」。两者分开：
    /// 前者由用户/运维给出（选中一台没有它的服务器会被拒绝），后者只用于「这台是不是换了身份」
    /// 的提示，并会在握手验过之后写回列表那一条（见 [recordTofu]）。
    private var tofu: Map<String, TofuStore.Record> = emptyMap()

    /** 信任库损坏时 fail closed；只有用户明确清除并重置后才能重新建立 TOFU。 */
    private var tofuStoreCorrupted: Boolean = false

    /// 最近一次连接的身份判定与它的地址：失败文案要说清「这次用的是什么身份」，而不只是「pin 不匹配」。
    private var lastIdentity: ServerIdentity.Decision? = null
    private var lastIdentityAddr: String? = null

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
        loadServerBook()
        loadTofu()
        loadDirectBook()
        loadConnectionHistory()
        prefillFromIntent()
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
     * 解析端点：内置默认 < 本地 `filesDir/endpoint.json` < 用户填写（SharedPreferences）。
     *
     * 三层都没有可用值时必须**明确报错**并把地址清空：静默连一个内置的局域网地址，
     * 会让「其实没配置」表现为「连不上某某机器」，排查方向整个跑偏。
     */
    private fun loadEndpoint() {
        val prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
        // 只为副作用调用（它把结果写进 `trust`）：身份取值必须在端点解析之前完成。
        loadTrust()
        val configFile = File(filesDir, EndpointConfig.CONFIG_FILE_NAME)
        val configText = if (configFile.exists()) runCatching { configFile.readText() }.getOrNull() else null
        try {
            val now = System.currentTimeMillis()
            // 端点只有「内置默认 / 运维下发的 endpoint.json」两层：用户从哪台服务器走，
            // 答案现在只在一处 —— 服务器列表（NYCD-183）。旧版本那条用户层（KEY_USER_ENDPOINT）
            // 因此不再读取：它还留在 prefs 里，但已经压不住运维下发的地址，也不会再被写。
            val resolved = EndpointConfig.resolve(now, configText, configFile.path, null)
            configLayerAddr = resolved.endpoint.addr
            endpoint = resolved
            lastEndpointAddr = resolved.endpoint.addr
            // 旧版本把 pin 与地址分开存，换被控端之后留下了「地址新、pin 旧」，现场表现
            // 就是一条看不出该做什么的 TLS_PIN_MISMATCH。这里按地址对账，对不上就清。
            val pinnedAddr = prefs.getString(KEY_SESSION_PIN_ADDR, null)
            val storedPin = sessionPinInput.text?.toString()?.trim().orEmpty()
            val migratedStalePin = storedPin.isNotEmpty() && pinnedAddr != null &&
                pinnedAddr != resolved.endpoint.addr
            if (migratedStalePin) clearSavedSessionPin(notify = false)
            endpointSummary = buildString {
                append(resolved.originLabel)
                resolved.identityElsewhereNote?.let { append(" · ").append(it) }
                if (migratedStalePin) append(" · 已清除上一台被控端的会话 pin（换被控端必须重新取身份）")
            }
            // 信令身份不再有输入框：它跟着列表的每一条走（[identityPin]），预填这一层只剩会话 pin
            // ——会话 pin **确实**参与会话通道的判定，所以照旧预填。
            resolved.identityElsewhere?.let {
                Log.i(TAG, "endpoint.identity.elsewhere addr=${resolved.endpoint.addr} owner=$it")
            }
            if (sessionPinInput.text.isNullOrBlank()) {
                resolved.endpoint.sessionPins.firstOrNull()?.let {
                    sessionPinInput.setText(it)
                    autoSessionPin = it.trim()
                }
            }
        } catch (e: Exception) {
            endpoint = null
            configLayerAddr = null
            endpointSummary = EndpointConfig.NO_ENDPOINT_MESSAGE
            showError("${EndpointConfig.NO_ENDPOINT_MESSAGE}（${e.message}）")
        }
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
        // 随包内置的 manifest 是「运维没下发之前」的身份来源（`pki/manifest.json` 的副本）。
        // 读不到就是没有内置身份，不是错误——候选/副本两条路仍然可用，最终由 ManifestTrust 报因。
        val bundled = try {
            assets.open(TrustKeys.BUNDLED_MANIFEST_ASSET).use { it.readBytes() }
        } catch (e: IOException) {
            Log.w(TAG, "trust.bundled.missing " + TrustKeys.BUNDLED_MANIFEST_ASSET + ": " + e.message)
            null
        }
        return try {
            val resolved = TrustResolver.resolve(
                filesDir = filesDir,
                nowMs = System.currentTimeMillis(),
                keys = TrustKeys.keySet(),
                devTrust = devTrust,
                bundled = bundled,
            )
            if (resolved.source == ManifestTrust.Source.DEV_TRUST) {
                DevTrust.announce("没有可用的签名 manifest（devtrust 开关已显式打开）")
            }
            Log.i(TAG, "trust.resolved " + TrustResolver.describe(resolved))
            trust = resolved
            resolved
        } catch (e: ManifestTrust.TrustException) {
            // 没有可信身份**不再是错误**（方案 §P0）：留空 pin 走 TOFU，第一次连上就把对端记下来。
            // 这里只留一行日志——再用 NO_TRUST_MESSAGE 报红，用户会以为必须先弄到一份 manifest。
            trust = null
            Log.w(TAG, "trust.unavailable (fallback=tofu) " + e.message)
            null
        }
    }

    /**
     * 清掉会话 pin（输入框 + 持久化）。
     *
     * 这是「换了被控端」唯一正确的动作：会话证书的 pin 跟着机器走，换机器必然对不上；
     * 而让用户去长按清空一个 64 位 hex 输入框，是没人会做的事（真机上就是这么卡住的）。
     * 清完之后这条会话由 lookup 下发的 pin 兜底（schema_rev 15），不需要用户再抄。
     */
    private fun clearSavedSessionPin(notify: Boolean) {
        sessionPinInput.setText("")
        autoSessionPin = null
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
            .remove(KEY_SESSION_PIN)
            .remove(KEY_SESSION_PIN_ADDR)
            .apply()
        if (notify) {
            Toast.makeText(this, "已清除会话 pin：重连时由被控端重新下发", Toast.LENGTH_SHORT).show()
        }
    }

    /**
     * 本次连接允许使用的配置层会话 pin。
     *
     * 只在「当前地址就是配置层地址」时生效：`session_pins` 描述的是**那台**被控端的证书，
     * 用户改了地址还拿旧 pin 去校验，只会得到一条 TLS_PIN_MISMATCH。
     */
    private fun configuredSessionPins(addr: String): List<String> {
        val pins = endpoint?.endpoint?.sessionPins.orEmpty()
        return if (pins.isNotEmpty() && addr == configLayerAddr) pins else emptyList()
    }

    /**
     * 把「这次连的是哪台」与它会话 pin 的对账结果落盘。
     *
     * 地址本身不进这里：它只存在于服务器列表（NYCD-183 之后不再有第二个能改它的地方）。
     * 这里只保留会话 pin —— 它属于**被控端那一个地址**，换地址必须跟着清，否则用户会撞上一条
     * 看不懂的 TLS_PIN_MISMATCH（见 [clearSavedSessionPin]）。
     */
    private fun persistSessionPin(addr: String) {
        val prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
        val editor = prefs.edit()
        // 会话 pin 跟地址一起存：只存地址而 pin 留在内存里，重装/重启后就会出现
        // 「地址对、身份没了」，表现为一条看不懂的「会话通道没有可信身份」。
        // 反过来，换了地址却留着旧 pin 更糟：那是「身份对不上」，报的是 TLS_PIN_MISMATCH，
        // 而用户不可能想到要去清一个 64 位 hex 输入框。
        val addrChanged = lastEndpointAddr != null && addr != lastEndpointAddr
        val typedSessionPin = sessionPinInput.text.toString().trim()
        val clearedStalePin = addrChanged && typedSessionPin.isNotEmpty() && typedSessionPin == autoSessionPin
        if (clearedStalePin) {
            // 只有「自动填进来的旧值」才清；用户当场手敲的新 pin 是他为这台机器准备的。
            sessionPinInput.setText("")
            autoSessionPin = null
            editor.remove(KEY_SESSION_PIN)
            editor.remove(KEY_SESSION_PIN_ADDR)
        } else if (typedSessionPin.isEmpty()) {
            editor.remove(KEY_SESSION_PIN)
            editor.remove(KEY_SESSION_PIN_ADDR)
        } else {
            editor.putString(KEY_SESSION_PIN, typedSessionPin)
            editor.putString(KEY_SESSION_PIN_ADDR, addr)
            // 故意**不**把它记成 autoSessionPin：那个字段的意思是「应用自己填进框里的值」，
            // 而这里存的是用户手敲的 pin —— 记成 auto 会让它在同一次运行的下一次连接里
            // 被 [PinField] 判成"不是用户填的"，用户刚敲的那个值就等于没说。
        }
        editor.apply()
        lastEndpointAddr = addr
        if (clearedStalePin) {
            Toast.makeText(this, "已清除上一台被控端的会话 pin：重连时由被控端重新下发", Toast.LENGTH_LONG).show()
        }
        val base = endpoint
        if (base != null) {
            // 身份那一栏显示**这次真的会用的**那条（判定刚在 buildTrust 里做完）：
            // 并列「地址来自某处、pin 来自另一处」只会让人以为问题出在自己填的 pin 上。
            val identity = lastIdentity?.takeIf { lastIdentityAddr == addr }?.source
                ?: ServerIdentity.Source.FIRST_USE
            endpointSummary = "端点建议值来源：${base.source.label} · 本次身份：${identity.label} · $addr"
        }
    }

    /**
     * pin 被拒时的附加诊断：**这条 pin 本来属于谁**。
     *
     * 只报 `TLS_PIN_MISMATCH` 会让运维去查 pin，而真实病根常常是「这条身份本来是另一台机器的」：
     * 旧文案「地址与身份来自不同来源」只是把两层的名字并列，用户读完仍然以为自己填错了 pin。
     * 现在分三种说人话的情形，且**绝不淡化 pin 失败本身**：
     *   - 这次用的是手填值 → 说清「清空 pin 框就按该地址自己的身份走 TOFU」；
     *   - 配置层为别的地址列了身份 → 点名那台地址（这句话是真病根）；
     *   - 都不是 → 不附加（错误本身就是答案：manifest 为**这个地址**签的 pin 与它出示的身份不符）。
     *
     * 「一条 pin 都没有」也走第三支：上面两支都要求**真的有一条 pin 在起作用**（手填/manifest 的
     * Pinned，或配置里另一台的身份），所以配置层与内置层都没给身份时这句话不会出现。
     * 这一点是硬要求：线上一台手机（NYCD-144）就是被一句"地址与身份来自不同来源"把
     * "网络不可达"诊断成了"pin 问题"，方向整个跑偏。
     */
    private fun mismatchHint(host: String, port: Int): String {
        val addr = "$host:$port"
        val parts = mutableListOf<String>()
        val decision = lastIdentity
        if (lastIdentityAddr == addr && decision is ServerIdentity.Decision.Pinned) {
            if (decision.source == ServerIdentity.Source.TYPED) {
                parts += "这次用的是服务器列表里那一条的 pin；在列表里编辑这台就能换掉它"
            } else {
                parts += "这条 pin 来自${decision.source.label}（${decision.from}），它描述的地址就是 $addr"
            }
        }
        endpoint?.identityElsewhere?.let {
            parts += "配置里另有一条身份属于 $it，本次没有使用它（身份只对各自的地址生效）"
        }
        if (parts.isEmpty()) return ""
        return "（" + parts.joinToString("；") + "）"
    }

    /** 允许用 intent extras 预填（配对二维码/自动化联调用），默认不自动连接。 */
    private fun prefillFromIntent() {
        val intent = intent ?: return
        intent.getStringExtra("code")?.let { connectStringInput.setText(it) }
        // 连接串（`--es connect 'ABCD-1234@主机:端口'`）：真机联调、扫码回调都走这一个入口。
        // 带服务器的串在界面上只属于「直连」页，信令这一页只收码 —— 所以 intent 这条
        // 自动化入口也照同一条规矩拆开：服务器写进列表并选中，字段里只留码。
        // 不拆的话，`--es connect 'CODE@server:port'` 会被上面的防线挡下来，联调直接失效。
        intent.getStringExtra("connect")?.let { raw ->
            val parsed = runCatching { ConnectCode.parse(raw) }.getOrNull()
            if (parsed?.carriesServer == true) {
                parsed.server?.let { server ->
                    selectServer(
                        ServerBook.upsert(
                            serverBook,
                            ServerBook.Entry(server.host, server.port),
                            System.currentTimeMillis(),
                        ),
                        persist = true,
                    )
                }
                connectStringInput.setText(parsed.code.orEmpty())
            } else {
                connectStringInput.setText(raw)
            }
        }
        // 地址与 pin（`--es host --es port --es pin`）：地址没有输入框了，这一组 extras 的语义
        // 就是「把这台加进列表并选中」（自动化脚本与联调都靠它）。pin 只跟着**同一个地址**落盘：
        // 旧实现把它放在一个不分地址的框里，现场 NYCD-143 因此把一台机器的 pin 用到了另一台上。
        prefillServerFromIntent(intent)
        // 会话通道的服务端 pin：真机联调时用 `--es session_pin <64 hex>` 传，
        // 免得在手机上逐个字符敲 64 位 hex（敲错的表现只是 TLS_PIN_MISMATCH）。
        intent.getStringExtra("session_pin")?.let { sessionPinInput.setText(it) }
        // 直连（NYCD-163）：`--es mode direct --es direct_host 192.168.1.10 --es direct_code ABCD-2345`。
        // 只预填、不自动连 —— 与上面 `connect` 那条同一个规矩。
        // 自动化/联调入口：直连目标没有输入框了，带进来的地址就**存进列表并选中**，
        // 否则 `--es direct_host` 这条既有流程会静默失效。
        intent.getStringExtra("direct_host")?.let { host ->
            val port = intent.getIntExtra("direct_port", 0).takeIf { it in 1..65535 } ?: loadDefaultPort()
            val entry = runCatching { DirectTargetBook.fromInput(null, host, port.toString()) }.getOrNull()
            if (entry != null) {
                selectDirectTarget(DirectTargetBook.upsert(directBook, entry), persist = true)
            }
            switchMode(ConnectScreen.Mode.DIRECT)
        }
        intent.getStringExtra("direct_code")?.let { directCodeInput.setText(it) }
        autoConnect = intent.getBooleanExtra("auto_connect", false)
        // 可选：直连场景被控端开了 --require-code 时，用 srp_code 做会话层 SRP-6a 握手。
        intent.getStringExtra("srp_code")?.let { srpCode = it }
        // 手势诊断（默认关）：`--ez diag_gesture true` 起会话，自动化就能直接录判定值。
        // 顶部诊断信息条不跟着开 —— 它有自己的按钮开关（COL-80）。
        if (intent.getBooleanExtra("diag_gesture", false)) {
            // 手势叠加层只给自动化/排查用；顶部那条信息条的开关是按钮的事，这里不动它。
            inputPad?.showGestureDiag = true
        }
    }

    /**
     * `--es host --es port --es pin`：把这台写进列表并选中。
     *
     * 写坏的值不当场连：pin 格式不对只记一行日志并丢弃 pin（地址仍然可用，只是「缺 pin，
     * 不能使用」），地址不合法则整条忽略 —— 让自动化拿到一条看得懂的结果，而不是一个静默的空操作。
     */
    private fun prefillServerFromIntent(intent: android.content.Intent) {
        val host = intent.getStringExtra("host")?.trim().orEmpty()
        val port = intent.getIntExtra("port", 0)
        if (host.isEmpty() || port !in 1..65535) return
        val server = try {
            ConnectCode.parseServerText("$host:$port")
        } catch (e: ConnectCode.FormatException) {
            Log.w(TAG, "intent.server.ignored reason=${e.message}")
            return
        }
        val identity = try {
            PinHex.normalize(intent.getStringExtra("pin"))
        } catch (e: IllegalArgumentException) {
            Log.w(TAG, "intent.identity.ignored addr=${server.addr} reason=${e.message}")
            null
        }
        selectServer(
            ServerBook.upsert(
                serverBook,
                ServerBook.Entry(server.host, server.port, pin = identity),
                System.currentTimeMillis(),
            ),
            persist = true,
        )
        // 只记「有没有身份」，不记值本身：身份指纹是安全材料，`secret` 门禁对此零容忍。
        Log.i(TAG, "intent.server addr=${server.addr} identity=${identity != null}")
    }

    // ---------- UI 构建 ----------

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
     * 被控端页：连接方式 → 开启监听（配对码 + 三态按钮）→ 媒体授权 → 入站历史 → 本机网络地址 → 日志。
     *
     * 2026-12-18（用户）：整页与桌面端被控页同序 —— **先选连接方式，再设配对码，最后才是那颗
     * 真的开始监听的按钮**。原来配对码与按钮都塞在「连接方式」卡里，两种方式的字段与主操作
     * 混在一起，看不出"选哪张卡决定怎么听"。设备信息仍然只在设置页出现一次（NYCD-186）。
     * 媒体授权卡是只读的：开关只在设置 → 通用里（每个设置只有一个可编辑处）。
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

        // 媒体授权：**只读**。开关只在设置 → 通用里（每个设置只有一个可编辑处），
        // 这里念状态 + 一条「在设置里改」的出路。
        val mediaCard = ui.card("媒体授权", "在设置里改")
        controlledMediaCameraRow = ui.row("", "")
        controlledMediaMicRow = ui.row("", "")
        mediaCard.body.addView(controlledMediaCameraRow.row)
        mediaCard.body.addView(controlledMediaMicRow.row)
        // 授权位和能力位是两件事：用户允许了，本批也仍然没有摄像头、也编不出 AAC。
        // 这里把能力如实说出来，省得主控端连上后等一路永远不来的画面/声音。
        mediaCard.body.addView(
            ui.hint("能力：摄像头本批未交付（capability.camera=0）；麦克风只到 PCM 采集，还没有 AAC 编码，本批不出声。"),
        )
        mediaCard.body.addView(ui.action(MediaConsent.CHANGE_IN_SETTINGS) { showPage(AppShell.Page.SETTINGS) })
        col.addView(mediaCard.root, ui.cardParams())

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
        netSection.body.addView(ui.hint("在主控端「已保存的被控端」里点「添加」，把这块地址与上面那个端口存成一台；端口用监听端口。"))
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

    private fun hostMediaCameraAllowed(): Boolean =
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
            .getBoolean(MediaConsent.KEY_CAMERA, MediaConsent.default())

    private fun hostMediaMicAllowed(): Boolean =
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
            .getBoolean(MediaConsent.KEY_MICROPHONE, MediaConsent.default())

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

        // 媒体支持：唯一可编辑处。被控端页那块只读状态读的是同一份值（renderMediaConsent）。
        section(general, SettingsCatalog.MEDIA)
        val (cameraRow, cameraSwitch) = mediaSwitchRow(SettingsCatalog.GENERAL_MEDIA_CAMERA, MediaConsent.KEY_CAMERA)
        settingsMediaCameraSwitch = cameraSwitch
        general.body.addView(cameraRow)
        val (micRow, micSwitch) = mediaSwitchRow(SettingsCatalog.GENERAL_MEDIA_MICROPHONE, MediaConsent.KEY_MICROPHONE)
        settingsMediaMicSwitch = micSwitch
        general.body.addView(micRow)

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
        renderMediaConsent()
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
        card.body.addView(ui.hint(
            "日志回答「刚才那一步做了什么」：走了哪条路、卡在哪一级、错误原文。它不写 logcat，也不上传。",
        ))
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
    private fun showPage(page: AppShell.Page) {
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

    private lateinit var connectStringInput: EditText
    private lateinit var inputHint: TextView
    private lateinit var serverNotice: TextView
    /** 被控端那一页上的同一行：它读的是**同一份**列表结论（[renderServerRow]）。 */
    private lateinit var controlledServerDropdown: DropdownPicker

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
    private lateinit var serverDropdown: DropdownPicker
    /** 设置页「设备信息」卡：设备 ID / 指纹两行可复制 + 一行身份状态。 */
    private lateinit var settingsDeviceIdRow: Ui.RowView
    private lateinit var settingsFingerprintRow: Ui.RowView
    private lateinit var settingsIdentityStatus: TextView
    /** 设置 → 通用 → 媒体支持：两个开关（唯一可编辑处）。 */
    private lateinit var settingsMediaCameraSwitch: Switch
    private lateinit var settingsMediaMicSwitch: Switch
    /** 被控端页那块**只读**的媒体授权状态：读的是同一份 prefs 值。 */
    private lateinit var controlledMediaCameraRow: Ui.RowView
    private lateinit var controlledMediaMicRow: Ui.RowView
    /** 主控页的连接历史：行列表 + 空态文字（清空按钮由模型给可用性）。 */
    private lateinit var connectionHistoryBox: LinearLayout
    private lateinit var connectionHistoryEmpty: TextView
    private lateinit var connectionClearAction: TextView

    /** 本机设备身份（异步读取；[deviceIdentityReason] 在不可用时给一句人话）。 */
    private var deviceIdentity: DeviceIdentity? = null
    private var deviceIdentityReason: String = "读取中…"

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
     * 工具条按钮：小字号、等分宽度、透明底。
     *
     * 不做成独立的控制面板行：那些行会把画面挤成一条缝，而画面才是这一页的主体。
     */
    /**
     * 抽屉 / 面板里的一枚按钮：高度钉在 [UiPalette.TOUCH_DP]（触摸目标下限），宽度由文字决定。
     *
     * 用 TextView + 自绘底而不是平台 Button：Button 的主题里带着 88dp 的最小宽度，
     * wrap_content 于是变成「每个按钮 88dp」（改前工具条被它撑回 1038px，真机实测）。
     */
    private fun barButton(label: String, onClick: () -> Unit): TextView = TextView(this).apply {
        text = label
        textSize = 12f
        gravity = Gravity.CENTER
        setTextColor(UiPalette.INK_ARGB)
        setPadding(dp(12), 0, dp(12), 0)
        background = barButtonBackground()
        isClickable = true
        isFocusable = true
        layoutParams = LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT,
            dp(UiPalette.TOUCH_DP),
        )
        setOnClickListener { onClick() }
    }

    /** 按钮的两态底：常态几乎透明、按下亮一点。整个 App 只有这一处画它。 */
    private fun barButtonBackground(): Drawable = StateListDrawable().apply {
        addState(
            intArrayOf(android.R.attr.state_pressed),
            GradientDrawable().apply {
                setColor(UiPalette.TILE_PRESSED_ARGB)
                cornerRadius = dp(UiPalette.RADIUS_TILE_DP).toFloat()
            },
        )
        addState(
            intArrayOf(),
            GradientDrawable().apply {
                setColor(UiPalette.TILE_ARGB)
                cornerRadius = dp(UiPalette.RADIUS_TILE_DP).toFloat()
            },
        )
    }

    /**
     * 面板 / 底栏底：半透明 + 1dp 细边框。
     *
     * 半透明是刻意的（远端画面要透得出来），但**必须有一条边**：不加描边，压在浅色画面上
     * 面板边界会「化开」，用户分不清哪里是自己点到的地方。
     */
    private fun surfaceBackground(cornerDp: Int): Drawable = GradientDrawable().apply {
        shape = GradientDrawable.RECTANGLE
        setColor(UiPalette.SURFACE_ARGB)
        setStroke(dp(UiPalette.STROKE_DP), UiPalette.STROKE_ARGB)
        cornerRadius = dp(cornerDp).toFloat()
    }

    /** 底栏槽位的底：常态透明（底栏本身够浅了）、按下亮一点、生效中描一圈强调色。 */
    private fun dockTileBackground(active: Boolean): Drawable {
        val idle = GradientDrawable().apply {
            cornerRadius = dp(UiPalette.RADIUS_TILE_DP).toFloat()
            setColor(if (active) UiPalette.TILE_PRESSED_ARGB else Color.TRANSPARENT)
            if (active) setStroke(dp(UiPalette.STROKE_DP), UiPalette.ACCENT_ARGB)
        }
        return StateListDrawable().apply {
            addState(
                intArrayOf(android.R.attr.state_pressed),
                GradientDrawable().apply {
                    setColor(UiPalette.TILE_PRESSED_ARGB)
                    cornerRadius = dp(UiPalette.RADIUS_TILE_DP).toFloat()
                },
            )
            addState(intArrayOf(), idle)
        }
    }

    /** 危险动作那一行：1dp 红边 + 极淡红底。红字、红边、电源图标，三重标识。 */
    private fun dangerRowBackground(): Drawable = GradientDrawable().apply {
        setColor(0x1AF85149)
        setStroke(dp(UiPalette.STROKE_DP), UiPalette.DANGER_ARGB)
        cornerRadius = dp(UiPalette.RADIUS_TILE_DP).toFloat()
    }

    /** 自绘图标 → drawable 资源。模型里只有名字（[SessionDock.Icon]），映射只此一处。 */
    private fun iconRes(icon: SessionDock.Icon): Int = when (icon) {
        SessionDock.Icon.KEYBOARD -> R.drawable.ic_dock_keyboard
        SessionDock.Icon.FILE -> R.drawable.ic_dock_file
        SessionDock.Icon.MOUSE -> R.drawable.ic_dock_mouse
        SessionDock.Icon.AUDIO -> R.drawable.ic_dock_audio
        SessionDock.Icon.CAMERA -> R.drawable.ic_dock_camera
        SessionDock.Icon.UNLOCK -> R.drawable.ic_dock_unlock
        SessionDock.Icon.DETAIL -> R.drawable.ic_dock_detail
        SessionDock.Icon.MORE -> R.drawable.ic_dock_more
        SessionDock.Icon.POWER -> R.drawable.ic_dock_power
    }

    /**
     * 归一化锚点拖动的**唯一**安装器（鼠标面板与底栏共用）。
     *
     * 手势：按下跟手移动，松手**停在放手的地方**（离边缘 8dp 以内才吸边），并把结果归一化后
     * 交给调用方落盘。位移按 rawX/rawY 算（屏幕坐标），不按 View 内坐标：拖动过程中 View 自己
     * 在动，用它自己的坐标系算会让「手指不动、面板自己滑走」—— 位移与位置互为参照的经典自激。
     *
     * [startDelayMs] 决定**怎么起步**，两条路各有理由：
     *   * 鼠标面板传 0：越过 slop 就拖。它有一块明显的掌托空白，按在控件上是点击、按在空白上
     *     是拖动，两者不打架。
     *   * 底栏传 [ViewConfiguration.getLongPressTimeout]：**长按起步**。底栏每一个像素都是按钮
     *     （7 枚槽位 + 内部 padding），普通按下即拖会让「手抖 10dp」变成「工具条挪了位、按钮没
     *     点到」；而 360dp 宽的竖屏也再塞不下一条专门的拖动手柄（7×48dp 已占满，见
     *     [SessionDock.SLOT_MAX]）。
     *
     * [onTap] 是轻点（长按没触发、也没移动）时的回调；返回 true 表示这一下已经被它吃掉，
     * 否则交给控件自己的 click（底栏的点击只写在 OnClickListener 一处，这里再切一次就会「点一下又弹回去」）。
     */
    private fun installAnchoredDrag(
        handle: View,
        target: () -> View?,
        anchorRead: () -> ToolbarAnchor,
        anchorWrite: (ToolbarAnchor) -> Unit,
        place: () -> Unit,
        draggingWrite: (Boolean) -> Unit,
        startDelayMs: Long,
        onTap: ((Float, Float) -> Boolean)? = null,
    ) {
        var downRawX = 0f
        var downRawY = 0f
        var startLeft = 0
        var startTop = 0
        var moving = false
        var started = false
        val slop = dp(DRAG_SLOP_DP).toFloat()
        val arm = Runnable {
            started = true
            draggingWrite(true)
            handle.performHapticFeedback(android.view.HapticFeedbackConstants.LONG_PRESS)
        }
        handle.setOnTouchListener { v, event ->
            val host = target() ?: return@setOnTouchListener false
            val lp = host.layoutParams as? FrameLayout.LayoutParams
                ?: return@setOnTouchListener false
            when (event.actionMasked) {
                android.view.MotionEvent.ACTION_DOWN -> {
                    downRawX = event.rawX
                    downRawY = event.rawY
                    startLeft = lp.leftMargin
                    startTop = lp.topMargin
                    moving = false
                    started = false
                    if (startDelayMs <= 0) {
                        started = true
                        draggingWrite(true)
                    } else {
                        handle.postDelayed(arm, startDelayMs)
                    }
                    true
                }
                android.view.MotionEvent.ACTION_MOVE -> {
                    val dx = event.rawX - downRawX
                    val dy = event.rawY - downRawY
                    if (started && !moving && hypot(dx, dy) > slop) moving = true
                    if (moving) {
                        // 拖动全程只夹在 stage 内：松手位置就是最终位置（8dp 内才吸边）。
                        lp.leftMargin = (startLeft + dx).roundToInt()
                            .coerceIn(0, (stage.width - v.width).coerceAtLeast(0))
                        lp.topMargin = (startTop + dy).roundToInt()
                            .coerceIn(0, (stage.height - v.height).coerceAtLeast(0))
                        host.layoutParams = lp
                    }
                    true
                }
                android.view.MotionEvent.ACTION_UP -> {
                    handle.removeCallbacks(arm)
                    draggingWrite(false)
                    if (moving && host.width > 0 && host.height > 0) {
                        anchorWrite(
                            FloatingToolbar.normalize(
                                lp.leftMargin + host.width / 2,
                                lp.topMargin + host.height / 2,
                                host.width, host.height, stage.width, stage.height,
                                dp(UiPalette.MARGIN_DP), dp(TOOLBAR_SNAP_DP), anchorRead(),
                            ),
                        )
                        place()
                    } else if (onTap?.invoke(event.x, event.y) != true) {
                        // 轻点一律交回控件自己：状态切换只写在 OnClickListener 一处。
                        v.performClick()
                    }
                    true
                }
                android.view.MotionEvent.ACTION_CANCEL -> {
                    handle.removeCallbacks(arm)
                    draggingWrite(false)
                    if (moving) place()
                    true
                }
                else -> false
            }
        }
    }

    /**
     * 浮动鼠标控制器：一只画出来的小鼠标（形状与面积见 [MousePanelLayout]）。
     *
     * 三颗按键走**同一个** [toggleMouseButton]（同一个 ButtonLatch），所以面板与抽屉里的
     * 锁存行天然一致；中缝的 ▲/▼ 是滚轮，走 [SessionClient.sendWheel] —— 与手势滚轮同一条
     * 通道、同一份格宽，落点是光标当前所在的归一化坐标。它是唯一还浮着的一块（可拖）。
     */
    private fun buildMousePanel(): MousePanelView {
        panelAnchor = loadPanelAnchor()
        val panel = MousePanelView(this).apply {
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT,
            ).apply { gravity = Gravity.TOP or Gravity.START }
            contentDescription = "鼠标控制面板"
            visibility = View.GONE
            onToggleButton = { button -> toggleMouseButton(button) }
            onClose = { closeMousePanel() }
            onWheelNotch = { direction -> sendPanelWheel(direction) }
        }
        mousePanel = panel
        panel.renderLatched(mouseButtons.held)

        // 拖动：三颗键与两个箭头各自吃点/吃按住，按在掌托与中缝空白处才移动面板
        // （子控件先拿到触摸，所以「控件可点、空白可拖」互不抢手势）。
        panel.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> placeMousePanel() }
        installAnchoredDrag(
            handle = panel,
            target = { mousePanel },
            anchorRead = { panelAnchor },
            anchorWrite = { next ->
                panelAnchor = next
                if (panel.width > 0 && panel.height > 0) {
                    panelWidth = panel.width
                    panelHeight = panel.height
                }
                persistPanelAnchor()
            },
            place = { placeMousePanel() },
            draggingWrite = { panelDragging = it },
            startDelayMs = 0,
            onTap = { x, y -> panel.tryBackgroundTap(x, y) },
        )
        panel.post { placeMousePanel() }
        return panel
    }

    /**
     * 中缝箭头出的一格滚轮：与手势滚轮同一条 [SessionClient.sendWheel]，只是方向由按钮给定。
     *
     * 落点用 [lastPoint]（输入面每次落点/移动都会更新它）—— 那正是「光标当前在哪」，
     * 而滚轮的语义是「滚光标底下的那块内容」，不是滚面板。
     */
    private fun sendPanelWheel(direction: Int) {
        val delta = WheelFeel.notchDelta(direction)
        Log.i(
            "NYCDESK",
            "panel_out=wheel dir=" + (if (direction > 0) "up" else "down") +
                " delta=" + delta + " at=" + lastPoint.x + "," + lastPoint.y,
        )
        verticalWheel(delta, lastPoint.x, lastPoint.y)
    }

    /** 面板的显示/隐藏：与工具条的收起态一样是持久化的（用户不想每次都重新打开）。 */
    /**
     * 面板上的 ✕：**先松开所有被锁存的键，再收起面板**。
     *
     * 顺序不能反：面板一收起，锁存状态就没有任何界面上还能用它，远端会留着一个永远按着的键。
     * 松手是幂等的，没锁存时什么都不发。
     */
    private fun closeMousePanel() {
        releaseMouseButtons("panel_close")
        applyOverlay(SessionOverlay.NONE, "close_mouse")
    }

    /** 按锚点把面板摆进 stage（与工具条同一套几何，只是尺寸不同）。 */
    private fun placeMousePanel() {
        val panel = mousePanel ?: return
        if (!::stage.isInitialized) return
        if (panelDragging) return
        if (panel.width > 0 && panel.height > 0) {
            panelWidth = panel.width
            panelHeight = panel.height
        }
        if (panelWidth <= 0 || panelHeight <= 0) return
        if (stage.width <= 0 || stage.height <= 0) return
        val pos = FloatingToolbar.place(
            panelAnchor, panelWidth, panelHeight,
            stage.width, stage.height, dp(UiPalette.MARGIN_DP),
        )
        val lp = panel.layoutParams as? FrameLayout.LayoutParams ?: return
        if (lp.leftMargin == pos.left && lp.topMargin == pos.top) return
        lp.leftMargin = pos.left
        lp.topMargin = pos.top
        panel.layoutParams = lp
        Log.i(
            "NYCDESK",
            "panel_rect=" + pos.left + "," + pos.top + "," + panelWidth + "x" + panelHeight +
                " anchor=" + panelAnchor.xFraction + "," + panelAnchor.yFraction +
                " open=" + !panelAnchor.collapsed + " stage=" + stage.width + "x" + stage.height,
        )
    }

    private fun loadPanelAnchor(): ToolbarAnchor {
        val raw = getSharedPreferences(PREFS_NAME, MODE_PRIVATE).getString(KEY_MOUSE_PANEL_ANCHOR, null)
            ?: return PANEL_ANCHOR_DEFAULT
        return ToolbarAnchor.decode(raw)
    }

    private fun persistPanelAnchor() {
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
            .putString(KEY_MOUSE_PANEL_ANCHOR, panelAnchor.encode())
            .apply()
    }

    // ---------- 常驻底栏与四块面板（NYCD-142：重建归类与布局） ----------

    /**
     * 建常驻底栏：尺寸由槽位数决定，位置由 [dockAnchor] 决定（默认右下），最多 [SessionDock.SLOT_MAX] 个槽位。
     *
     * 槽位由 [SessionDock.slots] 一处决定（顺序、图标、读屏文案、上限都在那边，有单测）。
     * 界面若另写一套顺序，单测验的就不是用户看到的那一行了。
     *
     * 拖动：每一枚槽位**长按起步**（见 [installAnchoredDrag]）把整条底栏挪走。整条可拖、但必须
     * 长按，是因为底栏上没有任何空白区域可以当手柄，而 360dp 竖屏也再塞不下一根专门的手柄。
     */
    private fun buildDock(): View {
        val bar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            background = surfaceBackground(UiPalette.RADIUS_DP)
            setPadding(dp(2), dp(2), dp(2), dp(2))
            contentDescription = "会话底栏（长按任意按钮可拖动整条底栏）"
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT,
            ).apply { gravity = Gravity.TOP or Gravity.START }
        }
        rebuildDockSlots(bar)
        dockAnchor = loadDockAnchor()
        dock = bar
        return bar
    }

    /**
     * 按当前倍数重建槽位，并把排列方向跟屏幕方向对齐（竖屏横排、横屏竖排）。
     *
     * 为什么整排重建而不是只改 orientation：槽位的宽度分配在两个方向上是两种 layoutParams
     * （横排是 weight 撑宽、竖排是 weight 撑高），只改方向会让「竖屏横排的那套尺寸」留在
     * 竖排里，结果是一列很宽的方块。
     */
    private fun rebuildDockSlots(bar: LinearLayout) {
        val portrait = portrait()
        bar.orientation = if (portrait) LinearLayout.HORIZONTAL else LinearLayout.VERTICAL
        bar.removeAllViews()
        dockSlots.clear()
        dockSlotLabels.clear()
        dockSlotIcons.clear()
        for (slot in SessionDock.slots(unlockLabel = remoteUnlock.gateLabel())) {
            val tile = buildDockSlot(slot)
            val lp = if (portrait) {
                LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f)
            } else {
                LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f)
            }
            bar.addView(tile, lp)
        }
        updateDockStates()
    }

    /**
     * 一枚槽位：图标为主、下面一行小字（用户 2026-12-04 的原话是「图标为主、文字为辅」）。
     *
     * 整块就是按钮 —— 点击目标不小于 [UiPalette.TOUCH_DP]，读屏读的是
     * [SessionDock.Slot.description]（图标与字都标成不入无障碍树，免得同一句话被念两遍）。
     */
    private fun buildDockSlot(slot: SessionDock.Slot): View {
        val tile = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
            background = dockTileBackground(active = false)
            contentDescription = slot.description
            isClickable = true
            isFocusable = true
        }
        val icon = ImageView(this).apply {
            setImageResource(iconRes(slot.icon))
            setColorFilter(UiPalette.INK_ARGB, PorterDuff.Mode.SRC_IN)
            importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
            layoutParams = LinearLayout.LayoutParams(dp(20), dp(20))
        }
        val label = TextView(this).apply {
            text = slot.label
            textSize = 9f
            gravity = Gravity.CENTER
            setTextColor(UiPalette.INK_MUTED_ARGB)
            importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
            setPadding(0, dp(2), 0, 0)
        }
        tile.addView(icon)
        tile.addView(label)
        tile.setOnClickListener { onDockSlotTapped(slot.id) }
        // 长按整条底栏一起走：底栏上没有空白可以当手柄（每一枚都是按钮），
        // 而 360dp 竖屏也放不下第八格专门的手柄（见 SessionDock.SLOT_MAX）。
        installAnchoredDrag(
            handle = tile,
            target = { dock },
            anchorRead = { dockAnchor },
            anchorWrite = { next ->
                dockAnchor = next
                persistDockAnchor()
            },
            place = { placeSheet() },
            draggingWrite = { dockDragging = it },
            startDelayMs = ViewConfiguration.getLongPressTimeout().toLong(),
        )
        dockSlots[slot.id] = tile
        dockSlotIcons[slot.id] = icon
        dockSlotLabels[slot.id] = label
        return tile
    }

    /**
     * 底栏槽位被点：键盘 / 文件 / 鼠标 / 声音 / 摄像头 / 解锁 / 更多各自一件事，**点一次就到位**。
     *
     * 三个开关里有两条是「立即执行的一次性动作」，不是面板：
     *   * 声音 / 摄像头：发控制消息，状态只认回执（见 [MediaSwitches]）；
     *   * 解锁：不可用时**当场说原因**（[RemoteUnlockState.gateReason]），不静默压灰 ——
     *     用户 2026-12-05 的原话是「服务不可用时按钮要显式说明原因而不是静默变灰」。
     */
    private fun onDockSlotTapped(id: String) {
        when (id) {
            // 用户 2026-12-15：这三枚要放进浮动工具条里，且点了必须有实际动作。
            SessionDock.SCREENSHOT -> captureRemoteScreenshot()
            SessionDock.RECORD -> toggleScreenRecording()
            SessionDock.LOCK_SCREEN -> onLockScreenTapped()
            SessionDock.UNLOCK -> onUnlockSlotTapped()
            else -> applyOverlay(overlay.tap(id), "dock_" + id)
        }
    }

    /** 两个开关的界面投影：小字、强调色、读屏文案三者一起刷。 */
    private fun applyMediaUi() {
        applyCameraWindow()
        // 控制页的「声音 / 摄像头」与底栏是同一份状态（都读 [mediaSwitches]）：一处变，
        // 另一处必须在同一拍变，否则两个页面会各说各话。
        applyControlUi()
    }

    private fun clearErrorIfMedia() {
        if (errorText.visibility == View.VISIBLE) errorText.visibility = View.GONE
    }

    /**
     * 收到 `session.audio_state`（schema_rev 24）。
     *
     * 三件事，顺序有意义：
     *  1. 状态交给 [MediaSwitches]（它只认回执，不认点击）—— 界面因此不会在请求发出的一瞬间
     *     就写「已开」；
     *  2. 真正开起来（Streaming）时按回执里的 ASC 起解码器/播放器；**没有 ASC 就报错**，
     *     不猜一份 —— 猜错只会让对端静默不出声，那是最难查的一种失败；
     *  3. 停止/被拒/出错一律停播：声音不许在状态已经变了之后还在响。
     */
    /**
     * 被控端外放的**真实**静音状态（schema_rev 29，COL-255）。
     *
     * 只记账，不做乐观置位：`muted == null` 表示还没收到过，界面必须显示"未知"；
     * `unsupported` 表示被控端这一版没有实现（Linux 被控端），重试无用。
     */
    private fun onHostAudioState(state: RemoteControlInbound.HostAudioState) {
        hostAudioMuted = state.muted
        hostAudioUnsupported = state.unsupported
        hostAudioLastMessage = state.message
        // 控制页那一枚静音按钮只认这条回执：不支持/失败当场变灰并写明原因，不许转圈。
        sessionControl.onHostAudioState(state.ok, state.muted, state.errorCode, state.message)
        applyControlUi()
    }

    private fun onAudioState(state: RemoteControlInbound.AudioState) {
        val changed = mediaSwitches.onState(
            MediaKind.AUDIO,
            state.audioId,
            state.state,
            state.errorCode,
            state.message,
        )
        when (state.state) {
            MediaSwitch.STATE_STREAMING -> {
                if (state.asc.isEmpty()) {
                    mediaSwitches.audio.onState(
                        MediaSwitch.STATE_ERROR,
                        state.audioId,
                        AudioMsg.ERROR_NO_DEVICE,
                        "被控端没有给出 AudioSpecificConfig（编码器未就绪）",
                    )
                    stopAudioPlayback("no_asc")
                } else if (!audioAscReady) {
                    audioPlayer.start(state.asc, state.sampleRate, state.channels)
                    audioAscReady = true
                    audioLastPlayed = 0L
                    // 这一轮播放的起点：判「有没有声音」要有一个确定的时间轴
                    // （见 [AudioPlaybackWatch]），否则「等了多久还没声」无从谈起。
                    audioStartedAtMs = SystemClock.elapsedRealtime()
                    audioWatch.reset()
                    Log.i(
                        TAG,
                        "audio_playback_start sample_rate=" + state.sampleRate +
                            " channels=" + state.channels + " asc=" + state.asc.size + "B",
                    )
                }
            }
            MediaSwitch.STATE_STOPPED -> stopAudioPlayback("peer_stopped")
            MediaSwitch.STATE_DENIED -> stopAudioPlayback("denied")
            MediaSwitch.STATE_ERROR -> stopAudioPlayback("peer_error")
            else -> Unit
        }
        if (changed) {
            applyMediaUi()
            val phase = mediaSwitches.audio.phase
            if (phase == MediaPhase.DENIED || phase == MediaPhase.ERROR) {
                showError(mediaSwitches.audio.hint())
            }
        }
        Log.i(
            TAG,
            "audio_state state=" + state.state + " error=" + state.errorCode +
                " device=" + state.audioId + " asc=" + state.asc.size + "B",
        )
    }

    /**
     * 每秒把「播放线程实际写出去的帧数」喂给开关，底栏小字显示成「声音 N/s」。
     *
     * 为什么用播出去的帧数而不是收到的包数：用户关心的是"有没有声音出来"。收到 48 包/秒但
     * 一帧都没播出去（解码器坏了 / 音频路由到不了）时，按收到的算会给出一个漂亮的读数 ——
     * 而那正是最需要看见的一种失败。
     */
    private fun refreshAudioRate() {
        if (!audioAscReady) {
            mediaSwitches.audio.setRate(0)
            return
        }
        val played = audioPlayer.stats.framesPlayed
        val rate = if (played >= audioLastPlayed) (played - audioLastPlayed).toInt() else 0
        audioLastPlayed = played
        mediaSwitches.audio.setRate(rate)
        val stats = audioPlayer.stats
        // 「开着但没有声音」的三种成因分开判（没收到包 / 收到了但一帧没播 / 播过又停了）。
        // 判据在 [AudioPlaybackWatch]（纯 Kotlin、JVM 单测），这里只负责把结论挂到界面上。
        val problem = audioWatch.evaluate(
            SystemClock.elapsedRealtime(),
            audioStartedAtMs,
            stats.packetsReceived,
            stats.framesPlayed,
            audioPlayer.lastError,
        )
        if (problem != null && problem != mediaSwitches.audio.lastProblem) {
            Log.w(
                TAG,
                "audio_problem packets=" + stats.packetsReceived + " played=" + stats.framesPlayed +
                    " error=" + (audioPlayer.lastError ?: "-") + " text=" + problem,
            )
            mediaSwitches.audio.noteProblem(problem)
            if (mediaSwitches.audio.isOn) showError(problem)
        } else if (problem == null && mediaSwitches.audio.lastProblem.isNotEmpty()) {
            mediaSwitches.audio.noteProblem("")
        }
        // 每 5 秒一行中间量：用户说「听不到」时，这三行数字能直接指出断在哪一跳
        // （收到 0 包 = 通道/对端；收到 N 包但 played=0 = 解码/输出；jitter=0 = 播放线程没跑）。
        if (++audioDiagTicks % 5 == 0) {
            Log.i(
                TAG,
                "audio_diag packets=" + stats.packetsReceived + " played=" + stats.framesPlayed +
                    " silence=" + stats.silenceFrames + " gaps=" + stats.gapsSkipped +
                    " late=" + stats.lateDropped + " overflow=" + stats.overflowDropped +
                    " jitter_ms=" + stats.jitterMs + " playing=" + stats.playing +
                    " music_vol=" + musicVolumeText() +
                    " peak_dbfs=" + String.format("%.1f", stats.peakDbfs) +
                    " lat_p50=" + stats.latencyP50Ms + "ms lat_p95=" + stats.latencyP95Ms + "ms" +
                    " latency=[" + (stats.latency?.describe() ?: "-") + "]" +
                    " rtt_ms=" + audioPlayer.rttMs +
                    " error=" + (audioPlayer.lastError ?: "-"),
            )
        }
        // 媒体音量被调到 0（或手滑按了静音）时，其它三个判据都是"正常"的：
        // 包在收、帧在播、抖动水位也满 —— 用户听到的仍是静音。这一条单独说出来，
        // 否则最省事的那个原因会一直是最后一个被想到的。
        val muted = musicVolume() == 0
        if (muted && mediaSwitches.audio.isOn && mediaSwitches.audio.lastProblem.isEmpty()) {
            Log.w(TAG, "audio_volume music_stream=0 hint=按音量键调大")
            mediaSwitches.audio.noteProblem("系统媒体音量是 0（按音量键调大）")
        } else if (!muted && mediaSwitches.audio.lastProblem.startsWith("系统媒体音量")) {
            mediaSwitches.audio.noteProblem("")
        }
        audioPlayer.lastError?.let { error ->
            if (mediaSwitches.audio.phase == MediaPhase.ON && mediaSwitches.audio.lastProblem.isEmpty()) {
                Log.w(TAG, "audio_decoder_failed reason=" + error)
                mediaSwitches.audio.noteProblem("解码器/音频输出失败：" + error)
                stopAudioPlayback("decoder_error")
            }
        }
        applyMediaUi()
    }

    /**
     * 媒体流当前音量（null = 读不到）。
     *
     * 为什么读的是 `STREAM_MUSIC`：AudioAttributes 用的是 `USAGE_MEDIA`，它按定义由
     * 媒体流承载 —— 也就是说**音量键调的就是它**。读出来是为了在"明明在播却没声音"
     * 时说清原因；不读出来，用户只能看到一句"没声音"。
     */
    private fun musicVolume(): Int? {
        val manager = getSystemService(AudioManager::class.java) ?: return null
        return try {
            manager.getStreamVolume(AudioManager.STREAM_MUSIC)
        } catch (_: Exception) {
            null
        }
    }

    private fun musicVolumeText(): String {
        val manager = getSystemService(AudioManager::class.java) ?: return "unknown"
        val pairs = try {
            manager.getStreamVolume(AudioManager.STREAM_MUSIC) to
                manager.getStreamMaxVolume(AudioManager.STREAM_MUSIC)
        } catch (_: Exception) {
            return "unknown"
        }
        return "" + pairs.first + "/" + pairs.second
    }

    /** 停播（幂等）：状态机已经在别处改好了，这里只负责把声音与账清零。 */
    private fun stopAudioPlayback(reason: String) {
        if (audioAscReady) {
            Log.i(TAG, "audio_playback_stop reason=" + reason)
        }
        audioPlayer.stop()
        audioAscReady = false
        audioLastPlayed = 0L
        audioStartedAtMs = 0L
        audioWatch.reset()
        mediaSwitches.audio.setRate(0)
    }

    /**
     * 底栏「远程解锁」被点。
     *
     * 不可用**也要能点**：点了就给一句能照着做的原因（去开服务 / 去被控端登录 / 去本机键盘）。
     * 服务状态还没查到（[UnlockGate.SERVICE_UNKNOWN]）时顺手发一次查询 —— 那是用户这一次
     * 点击唯一能推进的事情。
     */
    private fun onUnlockSlotTapped() {
        val gate = remoteUnlock.gate()
        Log.i("NYCDESK", "dock_tap=unlock gate=$gate")
        when (gate) {
            UnlockGate.READY -> onUnlockTapped()
            UnlockGate.SERVICE_UNKNOWN -> {
                requestUnlockServiceState()
                showError(remoteUnlock.gateReason())
            }
            else -> showError(remoteUnlock.gateReason())
        }
        applyUnlockUi()
    }

    /**
     * 面板可见性的**唯一**落地点：从 [SessionOverlay] 推出来，五块一起摆。
     *
     * 一次点击只改这一处状态，界面就不会出现「两块同时开着」或「按钮说不开、其实开着」。
     * 收起键盘时顺手清焦点、收输入法、抬起远端按键；收起鼠标面板时松开锁存键 ——
     * 这两条收尾与改前逐字节相同，只是入口从「各自的开合函数」收成了这一个。
     */
    private fun applyOverlay(next: SessionOverlay, reason: String) {
        val previous = overlay
        overlay = next
        if (previous.keyboard && !next.keyboard) {
            keyboardPanel?.field?.clearFocus()
            hideIme()
            // 收起时特殊键行一起藏起来：锁存的 Ctrl/Alt 不再有任何地方显示它，
            // 留着就是「看不见但按着」（COL-86 的同一条理由）。
            releaseAllKeys("keyboard_closed")
        }
        if (previous.mouse && !next.mouse) releaseMouseButtons("panel_close")

        showSheet(moreSheet, SessionDock.MORE)
        showSheet(detailSheet, SessionDock.DETAIL)
        showSheet(filePanel, SessionDock.FILE)
        showSheet(keyboardPanel, SessionDock.KEYBOARD)

        mousePanel?.let { panel ->
            panelAnchor = panelAnchor.withCollapsed(!next.mouse)
            panel.visibility = if (next.mouse) View.VISIBLE else View.GONE
            if (next.mouse) panel.post { placeMousePanel() }
        }

        if (next.detail) {
            refreshInfoPanel()
            startInfoTicker()
        } else if (previous.detail) {
            // 读数随面板一起停：后台每 1Hz 刷一块看不见的文字只是白烧电。
            stopInfoTicker()
        }
        if (next.file) renderFileSnapshot(fileSnapshot)
        if (next.keyboard) keyboardPanel?.post { focusKeyboardField() }

        updateDockStates()
        placeSheet()
        Log.i("NYCDESK", "overlay open=" + (overlay.openId ?: "none") + " reason=" + reason)
    }

    /**
     * 让某一块面板「该可见就淡入、该收起就淡出」。进出都 [UiPalette.ANIM_MS]，
     * 缓动是 ease-out（[UiPalette.easeOutCubic] 的口径），**不过冲** —— 用户明说不要弹跳。
     */
    private fun showSheet(sheet: View?, id: String) {
        if (sheet == null) return
        if (overlay.isOpen(id)) {
            if (sheet.visibility == View.VISIBLE) return
            sheet.animate().cancel()
            val offset = dp(UiPalette.SHEET_GAP_DP).toFloat()
            sheet.alpha = 0f
            sheet.translationY = if (portrait()) offset else 0f
            sheet.translationX = if (portrait()) 0f else offset
            sheet.visibility = View.VISIBLE
            sheet.animate()
                .alpha(1f)
                .translationY(0f)
                .translationX(0f)
                .setDuration(UiPalette.ANIM_MS)
                .setInterpolator(DecelerateInterpolator())
                .start()
        } else if (sheet.visibility == View.VISIBLE) {
            sheet.animate().cancel()
            sheet.animate()
                .alpha(0f)
                .setDuration(UiPalette.ANIM_MS)
                .setInterpolator(AccelerateInterpolator())
                .withEndAction {
                    // 淡出这 200ms 里用户可能又点开了它：那时 alpha 已经被新的一次淡入接管。
                    if (!overlay.isOpen(id)) {
                        sheet.visibility = View.GONE
                        sheet.alpha = 1f
                    }
                }
                .start()
        }
    }

    /** 底栏的状态投影：哪一枚生效中（强调色 + 描边）、文件活动计数、三个开关的小字。 */
    private fun updateDockStates() {
        setSlotActive(SessionDock.KEYBOARD, overlay.keyboard)
        setSlotActive(SessionDock.FILE, overlay.file)
        setSlotActive(SessionDock.MOUSE, overlay.mouse || mouseButtons.held != null)
        setSlotActive(SessionDock.MORE, overlay.more)
        val fileLabel = FileTransferText.entryLabel(fileSnapshot.activeCount)
        dockSlotLabels[SessionDock.FILE]?.text = fileLabel
        dockSlots[SessionDock.FILE]?.contentDescription =
            "文件：发送文件 / 正在传输 / 接收要约（点一次就打开面板）· " + fileLabel
        // 倍数读数从底栏搬到了「更多 → 适应屏幕」那一行：底栏这一格让给了摄像头开关
        // （8 枚 48dp 放不进 360dp 竖屏，见 SessionDock.SLOT_MAX）。
        setDockRowValue(SessionDock.ROW_FIT, currentZoomLabel())
        applyUnlockUi()
        applyMediaUi()
    }

    /** 一枚槽位的两种外观：生效中 = 强调色图标 + 描边；其余 = 前景色 + 透明底。 */
    private fun setSlotActive(id: String, active: Boolean) {
        dockSlots[id]?.background = dockTileBackground(active)
        val color = if (active) UiPalette.ACCENT_ARGB else UiPalette.INK_ARGB
        dockSlotIcons[id]?.setColorFilter(color, PorterDuff.Mode.SRC_IN)
        dockSlotLabels[id]?.setTextColor(if (active) UiPalette.ACCENT_ARGB else UiPalette.INK_MUTED_ARGB)
    }

    /** 当前倍数，两位小数：`1.00x` 与 `1.40x` 的差别必须看得出来（.1f 会把它抹平）。 */
    private fun currentZoomLabel(): String = String.format(Locale.US, "%.2fx", viewport.scale)

    /** 竖屏（高 ≥ 宽）—— 底栏贴底；横屏贴右侧。stage 还没测量时按竖屏算。 */
    private fun portrait(): Boolean =
        !::stage.isInitialized || stage.width <= 0 ||
            SessionDockLayout.isPortrait(stage.width, stage.height)

    /**
     * 底栏与四块面板落位。
     *
     * 底栏：尺寸只由槽位数决定（[SessionDockLayout.bar]），位置由 [dockAnchor] 算
     * （[FloatingToolbar.place]，与鼠标面板同一套）。转屏、换尺寸、弹输入法（Activity 是
     * adjustResize，stage 会缩）都走这一条 —— 归一化锚点在这里自动重新展开成像素。
     * 拖动过程中跳过重排：否则 stage 的 layout 回调会在每个 MOVE 之后把底栏拽回原位。
     */
    private fun placeSheet() {
        if (!::stage.isInitialized) return
        val stageW = stage.width
        val stageH = stage.height
        if (stageW <= 0 || stageH <= 0) return
        val density = resources.displayMetrics.density
        val size = SessionDockLayout.bar(
            stageW, stageH, density, SessionDock.slots().size,
        )
        val margin = dp(UiPalette.MARGIN_DP)
        val pos = FloatingToolbar.place(dockAnchor, size.width, size.height, stageW, stageH, margin)
        val bar = DockRect(pos.left, pos.top, pos.left + size.width, pos.top + size.height)
        dock?.let { view ->
            val wantPortrait = SessionDockLayout.isPortrait(stageW, stageH)
            if ((view.orientation == LinearLayout.HORIZONTAL) != wantPortrait) rebuildDockSlots(view)
            val lp = view.layoutParams as? FrameLayout.LayoutParams ?: return@let
            if (dockDragging) return@let
            if (lp.width != bar.width || lp.height != bar.height ||
                lp.leftMargin != bar.left || lp.topMargin != bar.top
            ) {
                lp.width = bar.width
                lp.height = bar.height
                lp.leftMargin = bar.left
                lp.topMargin = bar.top
                view.layoutParams = lp
            }
            Log.i(
                "NYCDESK",
                "dock_rect=" + bar.left + "," + bar.top + "," + bar.width + "x" + bar.height +
                    " anchor=" + dockAnchor.xFraction + "," + dockAnchor.yFraction +
                    " stage=" + stageW + "x" + stageH,
            )
        }
        placeOneSheet(moreSheet, SessionDock.MORE, bar, MORE_SHEET_HEIGHT_DP)
        placeOneSheet(detailSheet, SessionDock.DETAIL, bar, DETAIL_SHEET_HEIGHT_DP)
        placeOneSheet(filePanel, SessionDock.FILE, bar, FILE_SHEET_HEIGHT_DP)
        // 键盘面板不跟底栏走：它有自己的锚点（可拖到任意位置），见 [placeKeyboardPanel]。
        placeKeyboardPanel()
    }

    private fun loadDockAnchor(): ToolbarAnchor {
        val raw = getSharedPreferences(PREFS_NAME, MODE_PRIVATE).getString(KEY_DOCK_ANCHOR, null)
            ?: return DOCK_ANCHOR_DEFAULT
        return ToolbarAnchor.decode(raw)
    }

    private fun persistDockAnchor() {
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
            .putString(KEY_DOCK_ANCHOR, dockAnchor.encode())
            .apply()
    }

    /** 一块面板：宽「能用多少用多少」，高度取它想要的内容高度，再被可用区域夹一次。 */
    private fun placeOneSheet(sheet: View?, id: String, bar: DockRect, heightDp: Int) {
        if (sheet == null) return
        val rect = SessionDockLayout.sheet(
            stage.width, stage.height, resources.displayMetrics.density, bar, 0, heightDp,
        )
        val lp = sheet.layoutParams as? FrameLayout.LayoutParams ?: return
        if (lp.width == rect.width && lp.height == rect.height &&
            lp.leftMargin == rect.left && lp.topMargin == rect.top
        ) {
            return
        }
        lp.width = rect.width
        lp.height = rect.height
        lp.leftMargin = rect.left
        lp.topMargin = rect.top
        sheet.layoutParams = lp
        Log.i(
            "NYCDESK",
            "sheet_rect=" + id + "," + rect.left + "," + rect.top + "," + rect.width + "x" + rect.height,
        )
    }

    /** 面板外壳：统一底色 + 1dp 边框 + 表头（标题 + 关闭）。四块面板共用，样式因此天然一致。 */
    private fun sheetContainer(title: String, closeDescription: String): LinearLayout {
        val sheet = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            background = surfaceBackground(UiPalette.RADIUS_DP)
            visibility = View.GONE
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT,
            ).apply { gravity = Gravity.TOP or Gravity.START }
            contentDescription = title
        }
        sheet.addView(
            buildSheetHeader(title, closeDescription) {
                applyOverlay(SessionOverlay.NONE, "close_" + title)
            },
        )
        return sheet
    }

    private fun buildSheetHeader(title: String, closeDescription: String, onClose: () -> Unit): View =
        LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(12), dp(4), dp(4), 0)
            addView(
                TextView(this@MainActivity).apply {
                    text = title
                    textSize = 13f
                    setTextColor(UiPalette.INK_ARGB)
                    layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
                },
            )
            addView(barButton("✕", onClose).apply { contentDescription = closeDescription })
        }

    /** 面板正文：内容长了就滚，而不是把面板撑出屏幕。 */
    private fun scrollBody(content: View): ScrollView = ScrollView(this).apply {
        isFillViewport = false
        addView(content, ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)
    }

    private fun groupHeader(name: String): View = TextView(this).apply {
        text = name
        textSize = 11f
        setTextColor(UiPalette.INK_MUTED_ARGB)
        setPadding(dp(4), dp(8), dp(4), 0)
    }

    /**
     * 「更多」抽屉：断开 + 显示 + 输入/方向 + 远端 + 设置，分组由 [SessionDock.rows] 决定。
     *
     * 为什么低频动作全在这一层而不是再开一层：抽屉本身就是一级入口（底栏「更多」），
     * 进来之后一行一件事，**不再有第二个折叠层** —— 改前「展开工具条 → 更多 → 面板」那串
     * 就死在这儿。危险动作单独一行、红字红边、摆在最上面（它是要命的那一件）。
     */
    private fun buildMoreSheet(): LinearLayout {
        val sheet = sheetContainer("更多", "关闭更多")
        val body = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(12), 0, dp(12), dp(12))
        }
        var group = ""
        for (row in SessionDock.rows()) {
            if (row.group != group) {
                group = row.group
                body.addView(groupHeader(group))
            }
            if (row.id == SessionDock.ROW_SENSITIVITY) {
                body.addView(buildSensitivityRow())
            } else {
                body.addView(buildDrawerRow(row))
            }
        }
        sheet.addView(scrollBody(body), LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f,
        ))
        moreSheet = sheet
        return sheet
    }

    /**
     * 抽屉里的一行：左边名字、右边当前值。整行可点，高度 [UiPalette.TOUCH_DP]。
     *
     * [SessionDock.Row.description] 是稳定的人话（含状态时见 [setDockRowValue]），
     * 自动化与读屏都靠它定位，不靠行号或文字猜。
     */
    private fun buildDrawerRow(row: SessionDock.Row): View {
        val container = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(12), 0, dp(12), 0)
            isClickable = true
            isFocusable = true
            contentDescription = row.description
            background = if (row.danger) dangerRowBackground() else barButtonBackground()
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(UiPalette.TOUCH_DP),
            ).apply { topMargin = dp(UiPalette.GRID_DP) }
            setOnClickListener { onDrawerRowTapped(row.id) }
        }
        if (row.danger) {
            container.addView(ImageView(this).apply {
                setImageResource(R.drawable.ic_dock_power)
                setColorFilter(UiPalette.DANGER_INK_ARGB, PorterDuff.Mode.SRC_IN)
                importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
                layoutParams = LinearLayout.LayoutParams(dp(18), dp(18)).apply { rightMargin = dp(8) }
            })
        }
        container.addView(TextView(this).apply {
            text = row.label
            textSize = 13f
            setTextColor(if (row.danger) UiPalette.DANGER_INK_ARGB else UiPalette.INK_ARGB)
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        })
        val value = TextView(this).apply {
            text = ""
            textSize = 12f
            setTextColor(UiPalette.INK_MUTED_ARGB)
            gravity = Gravity.END
        }
        container.addView(value)
        dockRows[row.id] = container
        dockRowValues[row.id] = value
        return container
    }

    /** 滚轮灵敏度：读数 + 滑杆。落盘规则没变（只有 fromUser 才写），只是搬进了抽屉。 */
    private fun buildSensitivityRow(): View {
        val row = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(12), 0, dp(12), 0)
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(UiPalette.TOUCH_DP),
            )
        }
        sensitivityLabel = TextView(this).apply {
            textSize = 12f
            setTextColor(UiPalette.INK_MUTED_ARGB)
        }
        row.addView(sensitivityLabel)
        sensitivityBar = SeekBar(this).apply {
            max = ((TouchGestureTracker.MAX_WHEEL_SENSITIVITY -
                TouchGestureTracker.MIN_WHEEL_SENSITIVITY) * SENSITIVITY_STEPS_PER_UNIT).toInt()
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            contentDescription = "滚轮灵敏度"
            setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                override fun onProgressChanged(bar: SeekBar?, progress: Int, fromUser: Boolean) {
                    // fromUser 才落盘：程序化的 setProgress（进会话/还原）不该反过来改写配置。
                    if (!fromUser) return
                    setWheelSensitivity(
                        TouchGestureTracker.MIN_WHEEL_SENSITIVITY +
                            progress.toFloat() / SENSITIVITY_STEPS_PER_UNIT,
                    )
                }
                override fun onStartTrackingTouch(bar: SeekBar?) = Unit
                override fun onStopTrackingTouch(bar: SeekBar?) = Unit
            })
        }
        row.addView(sensitivityBar)
        return row
    }

    /**
     * 抽屉里的一行被点。
     *
     * 每一行只做一件事，而且**都不关抽屉**（除了断开）：用户常常要连着调两项
     * （放大一档再看诊断读数），每点一次就收起来是最烦的一种交互。
     */
    private fun onDrawerRowTapped(id: String) {
        when (id) {
            SessionDock.ROW_DISCONNECT -> confirmDisconnect()
            SessionDock.ROW_FIT -> resetZoomToFit()
            SessionDock.ROW_ACTUAL -> zoomToActualSize()
            SessionDock.ROW_ZOOM_IN -> zoomStep(ZOOM_STEP_FACTOR)
            SessionDock.ROW_ZOOM_OUT -> zoomStep(1.0 / ZOOM_STEP_FACTOR)
            SessionDock.ROW_DIAG -> toggleDiag()
            SessionDock.ROW_ROTATE -> rotateOrientation()
            SessionDock.ROW_LOCK -> toggleOrientationLock()
            SessionDock.ROW_LATCH_LEFT -> toggleMouseButton(MouseButtons.LEFT)
            SessionDock.ROW_LATCH_MIDDLE -> toggleMouseButton(MouseButtons.MIDDLE)
            SessionDock.ROW_MODE -> setInputMode(
                if (inputMode == PointerMotionPlanner.Mode.Absolute) {
                    PointerMotionPlanner.Mode.Incremental
                } else {
                    PointerMotionPlanner.Mode.Absolute
                },
            )
            SessionDock.ROW_LOCK_SCREEN -> onLockScreenTapped()
            SessionDock.ROW_PRIVACY -> onPrivacyScreenTapped()
            SessionDock.ROW_UNLOCK -> onUnlockTapped()
            SessionDock.ROW_UNLOCK_SERVICE -> onUnlockServiceTapped()
            // 详情从底栏搬到了这里（用户 2026-12-05）：它是「看读数」，与解锁是两件事。
            SessionDock.ROW_DETAIL -> applyOverlay(overlay.tap(SessionDock.DETAIL), "row_detail")
        }
        Log.i("NYCDESK", "drawer_row=" + id)
    }

    /** 一行「当前值」的唯一落字点：读到的人与读屏软件看到的是同一句。 */
    private fun setDockRowValue(id: String, value: String) {
        dockRowValues[id]?.text = value
    }

    /** 一行的可用性：不可点时压透明度 —— 自绘行没有 disabled 态，「按不动」与「没反应」得分开。 */
    private fun setDockRowEnabled(id: String, enabled: Boolean) {
        dockRows[id]?.let { row ->
            row.isEnabled = enabled
            row.isClickable = enabled
            row.alpha = if (enabled) 1f else 0.45f
        }
    }

    /** 一行「当前值」的语义变化（锁存中 / 方向已锁定）要能读出来，不只是颜色变。 */
    private fun setDockRowContentDescription(id: String, text: String) {
        dockRows[id]?.contentDescription = text
    }

    /**
     * 详情抽屉：目标屏 + 画面 / 链路 / 丢弃 + 连接详情（诊断块）。
     *
     * 它把改前**两块**浮窗（控制面板、「信息」面板）合成一块 —— 它们本来就是同一类东西
     * （这条连接现在怎么样），分开只是多一个锚点、多一个遮挡源。诊断块仍按 [diagReadout]
     * 单独开关：排查时打开、平时嫌它吵的那条需求没变。
     */
    private fun buildDetailSheet(): LinearLayout {
        val sheet = sheetContainer("详情", "关闭详情")
        val body = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(12), dp(4), dp(12), dp(12))
        }
        body.addView(buildDisplayPicker())
        infoText = TextView(this).apply {
            textSize = 11f
            setTextColor(UiPalette.INK_ARGB)
            // 逐行读数对齐；等宽字体让「fps / kbps / 丢弃」三行一眼扫得下来。
            typeface = Typeface.MONOSPACE
            text = SessionInfoText.compose(SessionInfoState(connected = false))
            setPadding(0, dp(8), 0, dp(8))
        }
        body.addView(infoText)

        // 连接详情（信令 / IP / 坐标 / 回包）：与「画面读数」是两个开关，见 [diagReadout]。
        val diagBlock = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        sessionMeta = TextView(this).apply {
            textSize = 11f
            setTextColor(UiPalette.INK_MUTED_ARGB)
        }
        diagBlock.addView(sessionMeta)
        coordReadout = TextView(this).apply {
            text = "坐标：—  ·  状态：未捕获"
            textSize = 11f
            setTextColor(UiPalette.ACCENT_ARGB)
            setPadding(0, dp(4), 0, 0)
        }
        diagBlock.addView(coordReadout)
        diagInfoBlock = diagBlock
        body.addView(diagBlock)

        sheet.addView(scrollBody(body), LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f,
        ))
        detailSheet = sheet
        return sheet
    }

    /**
     * 目标屏选择器（多屏）：屏表 ≤1 时整行隐藏 —— 绝大多数用户是单屏，
     * 不该为了一个用不到的功能多出两行控件。芯片横向滚动，避免窄屏换行。
     */
    private fun buildDisplayPicker(): View {
        val pickerRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            visibility = View.GONE
            setPadding(0, dp(4), 0, dp(4))
        }
        pickerRow.addView(TextView(this).apply {
            text = "目标屏"
            textSize = 12f
            setTextColor(UiPalette.INK_MUTED_ARGB)
            setPadding(0, 0, dp(8), 0)
        })
        val chipScroller = HorizontalScrollView(this).apply { isHorizontalScrollBarEnabled = false }
        val chipRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            // contentDescription 给的是一个**稳定标识**：自动化按它定位，不靠控件高度猜。
            contentDescription = "目标屏选择器"
        }
        chipScroller.addView(chipRow, ViewGroup.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
        ))
        pickerRow.addView(chipScroller, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        displayRow = pickerRow
        displayChipRow = chipRow
        return pickerRow
    }

    /**
     * 键盘面板（底栏「键盘」槽展开的那块，COL-265）。
     *
     * 点一次就进「能打字」：面板出现 + 拿焦点 + 请求输入法（见 [applyOverlay] 与
     * [focusKeyboardField]）。面板自己的结构、键位与拖动在 [KeyboardPanelView] 里，这里
     * 只负责两件它不该知道的事：把面板摆到**用户上次放的位置**，以及把事件接回发包路径。
     *
     * 位置不再跟着底栏走：用户 2026-12-11 要求「能整体拖到屏幕任意位置，并记住」。
     * 于是它与抽屉分开摆（[placeKeyboardPanel]），锚点存 [KEY_KEYBOARD_PANEL_ANCHOR]。
     */
    private fun buildKeyboardPanel(): KeyboardPanelView {
        keyboardAnchor = loadKeyboardAnchor()
        val panel = KeyboardPanelView(this).apply {
            host = keyboardHost
            lockedModifiers = { modifierState.lockedScanCodes }
            // 投递走与特殊键同一个单线程：两条通道各有独立 seq，必须按用户顺序发出。
            runOnIo = { block -> inputExecutor.execute(block) }
            runOnUi = { block -> runOnUiThread(block) }
            visibility = View.GONE
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT,
            ).apply { gravity = Gravity.TOP or Gravity.START }
        }
        keyboardPanel = panel
        panel.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> placeKeyboardPanel() }
        panel.post { placeKeyboardPanel() }
        refreshLatchedKeys()
        return panel
    }

    /**
     * 键盘面板落位：宽度「能用多少用多少」（上限 [KeyboardPad.WIDTH_DP]），高度取内容
     * 高度再被可视区的 [KeyboardPad.MAX_HEIGHT_FRACTION] 夹一次，位置由归一化锚点反解。
     *
     * 每次 stage 布局都会走到这里（转屏、弹收输入法），所以输入法把 stage 压矮时，面板会
     * 在同一帧内被夹进**当下**的可见区 —— 而不是留在屏幕外那一块。
     */
    private fun placeKeyboardPanel() {
        val panel = keyboardPanel ?: return
        if (!::stage.isInitialized) return
        val stageW = stage.width
        val stageH = stage.height
        if (stageW <= 0 || stageH <= 0) return
        val density = resources.displayMetrics.density
        val margin = dp(UiPalette.MARGIN_DP)
        val width = minOf(
            (stageW - 2 * margin).coerceAtLeast(0),
            UiPalette.px(KeyboardPad.WIDTH_DP, density),
        )
        if (width <= 0) return
        val lp = panel.layoutParams as? FrameLayout.LayoutParams ?: return
        val contentHeight = panel.contentHeightFor(width, stageH)
        val height = minOf(contentHeight, KeyboardPad.cappedHeight(contentHeight, stageH))
        if (lp.width == width && lp.height == height) {
            // 尺寸没变也要重算位置：转屏后同一个锚点落在另一个像素上。
            applyKeyboardPosition(panel, width, height)
            return
        }
        lp.width = width
        lp.height = height
        panel.layoutParams = lp
        applyKeyboardPosition(panel, width, height)
    }

    /** 按锚点算出左上角并落到 layoutParams（真实像素记进日志，真机验收读它）。 */
    private fun applyKeyboardPosition(panel: KeyboardPanelView, width: Int, height: Int) {
        val lp = panel.layoutParams as? FrameLayout.LayoutParams ?: return
        val pos = KeyboardShelf.place(
            keyboardAnchor,
            KeyboardShelf.Box(width, height),
            keyboardArea(),
        )
        if (lp.leftMargin == pos.left && lp.topMargin == pos.top) return
        lp.leftMargin = pos.left
        lp.topMargin = pos.top
        panel.layoutParams = lp
        Log.i(
            "NYCDESK",
            "keyboard_panel_rect=" + pos.left + "," + pos.top + "," + width + "x" + height +
                " anchor=" + keyboardAnchor.xFraction + "," + keyboardAnchor.yFraction +
                " stage=" + stage.width + "x" + stage.height,
        )
    }

    /** 键盘面板当前的可见区（stage 已经被 adjustResize 缩过，所以它就是「当下能看见的那块」）。 */
    private fun keyboardArea(): KeyboardShelf.Area = KeyboardShelf.Area(
        width = stage.width,
        height = stage.height,
        minVisiblePx = dp(KeyboardShelf.MIN_VISIBLE_DP),
        bottomInsetPx = KeyboardShelf.bottomInsetPx(resources.displayMetrics.density),
    )

    private fun loadKeyboardAnchor(): ToolbarAnchor {
        val raw = getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
            .getString(KEY_KEYBOARD_PANEL_ANCHOR, null)
            ?: return KeyboardShelf.DEFAULT
        return KeyboardShelf.decode(raw)
    }

    private fun persistKeyboardAnchor() {
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
            .putString(KEY_KEYBOARD_PANEL_ANCHOR, keyboardAnchor.encode())
            .apply()
    }

    /**
     * 拿焦点 + 弹输入法。放在 post 里是因为面板刚刚从 GONE 变成 VISIBLE：
     * 不可见的 EditText 拿不到焦点，而同一帧里请求输入法会被系统当成「窗口还没准备好」忽略。
     */
    private fun focusKeyboardField() {
        // 连点两下时，同步执行的那次「收起」可能已经先于这条 post 落地：
        // 此刻再去拿焦点就会留下一个「键盘面板已藏起来、输入法却还弹着」的状态。
        if (!overlay.keyboard) return
        val panel = keyboardPanel ?: return
        panel.focusField()
        val manager = getSystemService(INPUT_METHOD_SERVICE) as? InputMethodManager
        manager?.showSoftInput(panel.field, InputMethodManager.SHOW_IMPLICIT)
        // 真机验收读这一行：hasFocus=1 且 ime=requested 才算「点一下就进了输入态」。
        Log.i("NYCDESK", "keyboard_input focus=" + (if (panel.field.hasFocus()) 1 else 0) + " ime=requested")
    }

    /**
     * 「断开连接」的二次确认。
     *
     * 它现在在抽屉里、挨着一堆其它行，误触的代价却是整条会话 —— 改前它在一排按钮里挨着
     * 「最小化」，点错只是收起工具条；位置变了，防护也得跟着变。
     */
    private fun confirmDisconnect() {
        AlertDialog.Builder(this)
            .setTitle("断开连接？")
            .setMessage("当前会话会立刻停止，被控端回到等待状态。要再连得重新发起。")
            .setNegativeButton("取消", null)
            .setPositiveButton("断开") { _, _ -> leaveSession() }
            .show()
    }

    /**
     * 滚轮发送器：纵向与横向只差「走哪个字段」和日志里的方向文案。
     *
     * 抽出来是因为两条路的其余部分（写 socket、读 sent/echo 计数、失败提示）完全相同，
     * 各写一份就是复制块，也会让「横向忘了捕捉异常」这种漏项悄悄活下来。
     */
    private fun wheelHandler(horizontal: Boolean): (delta: Int, x: Int, y: Int) -> Unit =
        { delta, x, y ->
            val s = session
            val direction = when {
                horizontal && delta > 0 -> "右滚"
                horizontal -> "左滚"
                delta > 0 -> "上滚"
                else -> "下滚"
            }
            val label = if (horizontal) "横向滚轮" else "滚轮"
            // 定性结果的落点必须可查：真机上「这一划被判成滚动还是缩放」只有控件自己知道，
            // 而它正是用户唯一能感知的判据（双侧画面都在动，光看截图分不清）。
            // 落点也要能查：验收要的是「格数 + 落在远端的哪一点」，只报格数说不清滚的是哪块内容。
            Log.i(
                "NYCDESK",
                "gesture_out=wheel axis=${if (horizontal) "h" else "v"} delta=$delta at=$x,$y",
            )
            if (s == null) {
                coordReadout.text = "坐标：($x, $y)  ·  $label $delta（$direction，模拟预览）"
            } else {
                inputExecutor.execute {
                    try {
                        if (horizontal) {
                            s.sendHWheel(delta, NormalizedPoint(x, y))
                        } else {
                            s.sendWheel(delta, NormalizedPoint(x, y))
                        }
                        val sent = s.sentCount
                        val echo = s.echoCount
                        runOnUiThread {
                            coordReadout.text =
                                "坐标：($x, $y)  ·  $label $delta（$direction）·  已发送 $sent / 回显 $echo"
                        }
                    } catch (e: Exception) {
                        runOnUiThread {
                            coordReadout.text = "坐标：($x, $y)  ·  $label 发送失败：${e.message}"
                        }
                    }
                }
            }
        }

    /**
     * 刷新详情抽屉里的读数。**不跟帧走**是刻意的 —— 没帧的时候（黑屏、卡死、断流）
     * 恰恰是最需要看读数的时候，而「跟帧刷新」在那时一行都不会更新，看起来像界面死了。
     */
    private val infoTickTask = object : Runnable {
        override fun run() {
            if (infoText == null) return
            refreshInfoPanel()
            infoTicker.postDelayed(this, INFO_REFRESH_MS)
        }
    }

    private fun startInfoTicker() {
        infoTicker.removeCallbacks(infoTickTask)
        infoTicker.postDelayed(infoTickTask, INFO_REFRESH_MS)
    }

    private fun stopInfoTicker() {
        infoTicker.removeCallbacks(infoTickTask)
    }

    // ---------- 文件传输面板（NYCD-141）：入口 / 选文件 / 进度 / 结局 ----------

    /**
     * 「发送文件」这一条路要把面板打开：SAF 回来时用户最迟一次点击内就该看到东西。
     */
    private fun openFileSheet() {
        applyOverlay(SessionOverlay(file = true), "file")
    }

    /**
     * 让系统文件选择器出马（SAF `ACTION_OPEN_DOCUMENT`）。
     *
     * 为什么不用 `GET_CONTENT`：`OPEN_DOCUMENT` 给的是**长期可读的 content URI** 与真实
     * 大小，而这份文件可能要读好几分钟；`GET_CONTENT` 的实现方可能给一个一次性临时副本，
     * 传一半就没了。类型用通配（任意文件）：传文件就是"任意文件"，不该只让用户挑图片。
     */
    private fun pickFileForSend(targetDir: String = "") {
        pendingUploadTarget = targetDir
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "*/*"
        }
        try {
            startActivityForResult(intent, REQ_PICK_FILE)
        } catch (e: Exception) {
            Toast.makeText(this, "打不开系统文件选择器：${e.message}", Toast.LENGTH_LONG).show()
        }
    }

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
        if (requestCode != REQ_PICK_FILE) return
        val uri = data?.data
        if (resultCode != RESULT_OK || uri == null) return
        startFileSend(uri)
    }

    /**
     * 开始发送一个 SAF 文件。打开 fd 是 I/O，放后台线程；主线程只负责把面板摆出来 ——
     * 用户点了「发送文件」，最迟一次点击内就该看到东西。
     */
    private fun startFileSend(uri: android.net.Uri) {
        val controller = fileTransfer
        if (controller == null) {
            Toast.makeText(this, "当前没有会话，无法发送文件", Toast.LENGTH_SHORT).show()
            return
        }
        openFileSheet()
        fileIo.execute {
            val source = try {
                ContentFileSource.open(contentResolver, uri)
            } catch (e: Exception) {
                runOnUiThread {
                    Toast.makeText(
                        this,
                        "读不了这个文件：${e.message ?: e.javaClass.simpleName}",
                        Toast.LENGTH_LONG,
                    ).show()
                }
                return@execute
            }
            if (!controller.send(source, targetDir = pendingUploadTarget)) {
                runOnUiThread {
                    Toast.makeText(this, "还有一份文件在传，等它结束再发下一份", Toast.LENGTH_SHORT).show()
                }
            }
        }
    }

    /**
     * 把远端目录画进控制页的「文件」卡（schema_rev 30，NYCD-234）。
     *
     * 只在出错时显示说明文字（用户明确要求过）：正常状态只有"路径 + 项 + 传输行"三样。
     * 每一项 56dp 高，与通道行同一个尺寸 —— 同一个面板里两种行高会让手指落空。
     */
    /** 文件管理页里「被控端」那一侧的数据源（浏览已接入；写操作等能力层）。 */
    private fun fileManagerRemoteSource(): FmRemoteSource = object : FmRemoteSource {
        override fun snapshot(): FmRemoteSnapshot = fileManagerRemoteSnapshot()
        override fun start() { remoteBrowser?.start() }
        override fun enter(name: String) { remoteBrowser?.enter(name) }
        override fun up() { remoteBrowser?.up() }
        override fun refresh() { remoteBrowser?.refresh() }
        override val opsAvailable: Boolean
            get() = fileOps != null && remoteBrowser != null
        override val opsReason: String
            get() = when {
                remoteBrowser == null -> "当前没有会话：先连上被控端再浏览对方文件"
                else -> "跨机复制 / 移动到对侧要走传输通道，这一版先接被控端本机四项：新建 / 删除 / 改名 / 移动"
            }
        override fun pathFor(dir: String, name: String): String = FileBrowseMsg.childPath(dir, name)
        override fun mutate(mutation: FmRemoteMutation, callback: (String?) -> Unit) {
            val ops = fileOps
            if (ops == null) {
                callback(opsReason)
                return
            }
            when (mutation) {
                is FmRemoteMutation.MakeDirectory -> ops.makeDirectory(mutation.path, callback)
                is FmRemoteMutation.Delete -> ops.delete(mutation.path, mutation.recursive, callback)
                is FmRemoteMutation.Rename -> ops.rename(mutation.path, mutation.name, callback)
                is FmRemoteMutation.Move -> ops.move(mutation.from, mutation.to, callback)
            }
        }
    }

    private fun fileManagerRemoteSnapshot(): FmRemoteSnapshot {
        val browser = remoteBrowser
            ?: return FmRemoteSnapshot(available = false, reason = "当前没有会话：先连上被控端再浏览对方文件")
        val current = browser.current
        return FmRemoteSnapshot(
            path = current.path,
            root = current.root,
            entries = current.entries.map { FsEntry(it.name, it.size, it.isDir) },
            loading = current.loading,
            errorText = current.errorText,
            available = true,
        )
    }

    /** 打开文件管理全屏页：盖住控制页，返回键先关它（会话不断）。
     *
     * 本机侧不再拿 `getExternalFilesDir()` 当根（那不是用户的存储：里面只有本应用写的文件，
     * 而且它的父目录 `Android/data` 在 Android 11+ 不允许列举）。根是一张位置表，
     * 见 [localRoots] 与 `files/LocalRoots.kt` 里的现场说明。
     */
    private fun openFileManager() {
        if (fileManagerView != null) return
        val view = FileManagerView(
            context = this,
            ui = ui,
            store = LocalFileStore(),
            roots = localRoots(),
            remote = fileManagerRemoteSource(),
            onStorageAccess = { openAllFilesAccessSettings() },
            // 手机 → 电脑的入口就在这一页的标题栏（2026-12-18）：它走的是原有的
            // startFileSend()/openFileSheet() 链路，不另造一条传输路径。
            //
            // 先关这一页再开选择器：传输面板挂在会话页上，被文件管理挡住就等于
            // "点了没反应"（面板与页面同在一个 FrameLayout，后者后加、盖在上面）。
            onSendFile = {
                closeFileManager()
                pickFileForSend()
            },
            onClose = { closeFileManager() },
        )
        pageHost.addView(
            view,
            FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT,
            ),
        )
        fileManagerView = view
    }

    /**
     * 本机侧的位置表（顺序按用户找文件的习惯：整机 → 下载 → 文档 → 图片 → 相机 → 电影 → 本应用）。
     *
     * 旧版只有应用专属目录一条，用户看到的是「一个空目录 + 上一级之后什么都没有」。
     * 能否列举**现场探测**（[fmCanList]，不看 `Environment.isExternalStorageManager()`——
     * 两者会不一致，而用户看到的就是列表有没有东西）；同一物理目录去重。
     */
    private fun localRoots(): List<FmRoot> {
        val candidates = mutableListOf(
            FmRoot("整机存储", Environment.getExternalStorageDirectory()),
            FmRoot("下载", Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS)),
            FmRoot("文档", Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOCUMENTS)),
            FmRoot("图片", Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_PICTURES)),
            FmRoot("相机", Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DCIM)),
            FmRoot("电影", Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_MOVIES)),
        )
        (getExternalFilesDir(null) ?: filesDir).let { candidates.add(FmRoot("本应用目录（无需授权）", it)) }
        return fmUsableRoots(candidates)
    }

    /** 送用户去「所有文件访问」那一页；授权回来 [onResume] 会重新探测位置表。 */
    private fun openAllFilesAccessSettings() {
        if (Environment.isExternalStorageManager()) return
        val appUri = Uri.parse("package:$packageName")
        try {
            startActivity(Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION, appUri))
        } catch (e: ActivityNotFoundException) {
            try {
                startActivity(Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION))
            } catch (e2: ActivityNotFoundException) {
                note("这台系统没有「所有文件访问」设置页（${e.message ?: "无入口"}）：${e2.message ?: "无入口"}")
            }
        }
    }

    override fun onResume() {
        super.onResume()
        // 从系统授权页回来（或存储状态变化）后重算位置表：读不到的那几条当场变成可进入。
        fileManagerView?.setRoots(localRoots())
    }

    private fun closeFileManager() {
        val view = fileManagerView ?: return
        pageHost.removeView(view)
        fileManagerView = null
    }

    private fun renderRemoteDir(snapshot: RemoteDirSnapshot) {
        remoteDir = snapshot
        fileManagerView?.onRemoteSnapshot(fileManagerRemoteSnapshot())
    }

    private fun renderFileSnapshot(snapshot: FileTransferSnapshot) {
        fileSnapshot = snapshot
        updateDockStates()
        fillTransferLists(fileRowsContainer, fileOffersContainer, fileEmptyHint, snapshot)
        noteFileRejection(snapshot)
        applyControlUi()
    }

    /** 把一份快照画进一组（行 / 要约 / 空提示）控件。两处面板共用，避免第二份渲染逻辑漂移。 */
    private fun fillTransferLists(
        rows: LinearLayout?,
        offers: LinearLayout?,
        empty: TextView?,
        snapshot: FileTransferSnapshot,
    ) {
        if (rows == null || offers == null) return
        rows.removeAllViews()
        for (row in snapshot.rows) rows.addView(fileRowView(row))
        offers.removeAllViews()
        for (offer in snapshot.offers) offers.addView(fileOfferView(offer))
        empty?.visibility =
            if (snapshot.rows.isEmpty() && snapshot.offers.isEmpty()) View.VISIBLE else View.GONE
    }

    /**
     * 对端拒收文件：把原因交给控制页，文件按钮当场变灰（COL-267 用例⑨）。
     *
     * 判据用 [FileTransferText] 自己那两句，而不是在这里另拼一份中文：两处各写一份，
     * 改了一处另一处就永远不命中，表现是「对端不支持文件」时按钮照旧可点 —— 而用户点
     * 提交之后仍然什么也不会发生。
     */
    private fun noteFileRejection(snapshot: FileTransferSnapshot) {
        val unsupported = FileTransferText.rejectReason(com.nycdesk.app.protocol.FileRejectReason.Unsupported)
        val denied = FileTransferText.rejectReason(com.nycdesk.app.protocol.FileRejectReason.Denied)
        val hit = snapshot.rows.firstOrNull {
            it.stage == TransferStage.FAILED && (it.detail == unsupported || it.detail == denied)
        } ?: return
        if (sessionControl.fileProblem == hit.detail) return
        sessionControl.onFileRejected(hit.detail)
    }

    /** 一行传输：文件名 / 进度 / 状态 / 取消。**失败的那一行留在面板上**，不静默消失。 */
    private fun fileRowView(row: TransferRow): View {
        val column = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(0, dp(6), 0, dp(6))
        }
        column.addView(TextView(this).apply {
            text = row.name
            textSize = 13f
            setTextColor(Color.parseColor("#E6EDF3"))
            isSingleLine = true
        })
        column.addView(TextView(this).apply {
            text = FileTransferText.progress(
                row.sentBytes, row.totalBytes, row.rateBytesPerSecond, row.etaMs,
            )
            textSize = 11f
            setTextColor(Color.parseColor("#8B949E"))
        })
        column.addView(TextView(this).apply {
            text = FileTransferText.status(row)
            textSize = 11f
            // 失败/被拒是红，成功是绿，进行中是蓝：三种结局在面板上一眼分得开。
            setTextColor(
                Color.parseColor(
                    when (row.stage) {
                        TransferStage.FAILED -> "#F85149"
                        TransferStage.CANCELLED -> "#D29922"
                        TransferStage.DONE -> "#3FB950"
                        else -> "#58A6FF"
                    },
                ),
            )
        })
        if (row.active && row.stage != TransferStage.HASHING) {
            column.addView(barButton("取消发送") { fileTransfer?.cancel(row.id) }.apply {
                contentDescription = "取消发送 " + row.name
            })
        }
        return column
    }

    /**
     * 一条接收要约：文件名与大小摆在按钮旁边，两个显式按钮。
     *
     * 「接收」在本版**如实回 Unsupported**：接收端的落盘实现是下一段的事，假装接受会让
     * 对端一直等一个永远不来的 chunk。按钮留着是因为面板结构这一轮就要定型，而
     * "按下去会怎样"必须写在按钮旁边。
     */
    private fun fileOfferView(offer: com.nycdesk.app.net.IncomingOffer): View {
        val column = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(0, dp(6), 0, dp(6))
        }
        column.addView(TextView(this).apply {
            text = FileTransferText.offer(offer.name, offer.size)
            textSize = 12f
            setTextColor(Color.parseColor("#E6EDF3"))
        })
        val row = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, dp(4), 0, 0)
        }
        row.addView(barButton("接收") { fileTransfer?.decideOffer(offer.id, accept = true) }.apply {
            contentDescription = "接收 " + offer.name + "（本版暂不支持，会如实拒绝并说明原因）"
        }, LinearLayout.LayoutParams(0, dp(UiPalette.TOUCH_DP), 1f))
        row.addView(barButton("拒绝") { fileTransfer?.decideOffer(offer.id, accept = false) }.apply {
            contentDescription = "拒绝 " + offer.name + "（把原因回给对端）"
        }, LinearLayout.LayoutParams(0, dp(UiPalette.TOUCH_DP), 1f))
        column.addView(row)
        column.addView(TextView(this).apply {
            text = "接收需要下一版（本版只有发送）；点「接收」会如实告诉对方本机暂不支持"
            textSize = 10f
            setTextColor(Color.parseColor("#8B949E"))
            setPadding(0, dp(2), 0, 0)
        })
        return column
    }

    /**
     * 建文件面板：标题栏（抓手 / 标题 / 关闭）+ 发送按钮 + 接收要约区 + 传输列表。
     *
     * 与信息面板同一套浮动机制（归一化锚点 + 夹取 + 吸边），因为它同样要能挪开让出画面。
     */
    /**
     * 文件面板（NYCD-141 的入口与内容都在这里）：发送文件 / 传输列表 / 接收要约。
     *
     * 外壳换成统一的 [sheetContainer]：同一个 App 的面板必须是同一种样子 —— 改前这块是
     * `setBackgroundColor("#F0161B22")` 的直角方框，旁边那块控制面板是圆角，一眼就看得出
     * 是两次不同时期贴上去的。
     */
    private fun buildFileSheet(): LinearLayout {
        val sheet = sheetContainer("文件", "关闭文件面板")
        val body = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(12), dp(4), dp(12), dp(12))
        }
        val pick = barButton("发送文件…") { pickFileForSend() }.apply {
            contentDescription = "发送文件：打开系统文件选择器"
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(UiPalette.TOUCH_DP),
            )
        }
        body.addView(pick)
        body.addView(barButton("文件管理…") { openFileManager() }.apply {
            contentDescription = "打开文件管理：本机与被控端"
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(UiPalette.TOUCH_DP),
            )
        })
        fileEmptyHint = TextView(this).apply {
            text = "还没有传输。点上面的「发送文件…」选一份文件，发给对面的电脑。"
            textSize = 11f
            setTextColor(UiPalette.INK_MUTED_ARGB)
            setPadding(0, dp(8), 0, 0)
        }
        body.addView(fileEmptyHint)
        fileOffersContainer = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        body.addView(fileOffersContainer)
        fileRowsContainer = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        body.addView(fileRowsContainer)
        sheet.addView(scrollBody(body), LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f,
        ))
        filePanel = sheet
        return sheet
    }

    /** 把当前会话的真实数字拼进面板。所有字段都取自会话对象，不猜、不留上一次的值。 */
    private fun refreshInfoPanel() {
        infoText?.text = SessionInfoText.compose(infoState())
    }

    private fun infoState(): SessionInfoState {
        val sess = session
        val display = displays.firstOrNull {
            (if (it.isPrimary) 0 else it.id) == selectedDisplayId
        } ?: displays.firstOrNull().takeIf { selectedDisplayId == 0 }
        return SessionInfoState(
            connected = sess != null,
            width = display?.width ?: 0,
            height = display?.height ?: 0,
            fpsTenths = (infoRate.fps() * 10).roundToInt(),
            kbps = infoRate.kbps().roundToInt(),
            frames = sess?.frameCount ?: 0,
            tls = sess?.negotiatedProtocol,
            route = sessionRouteKind,
            pathNote = sessionPathNote,
            pinVerified = sess?.verifiedPin != null,
            dropTimeout = sess?.droppedTimeout ?: 0,
            dropMismatch = sess?.droppedMismatch ?: 0,
            dropStream = sess?.droppedStream ?: 0,
            dropOverflow = sess?.droppedOverflow ?: 0,
            displayLabel = display?.let {
                if (it.isPrimary) "主屏" else "屏 " + it.id + "（" + it.width + "×" + it.height + "）"
            },
            deviceId = peerDeviceId,
            target = sess?.adaptiveTargets ?: com.nycdesk.app.net.SessionTargets(),
            qos = sess?.sessionQos ?: com.nycdesk.app.net.SessionQos(),
        )
    }



    /** 浮动控制面板落位：与工具条、鼠标面板同一套 place（归一化中心 + 承边夹取）。 */
    /**
     * 抬起远端所有按键（COL-86）。
     *
     * 为什么要有这一个出口，而不是在各处「补发一条 up」：远端被按着的键会按系统自动重复
     * 速率一直出字符（用户报的「连续 aaaa…」）。补 up 的做法要求每条中断路径都记得自己
     * 漏了哪一条 up —— 漏掉一条就是无限重复。这里改成「什么都不问，全部抬起」：
     * 失焦、面板收起/关闭、Activity 暂停、发送异常，全部走这里。
     *
     * 代价是这些时刻会顺带清掉远端锁存的修饰键与鼠标按键；那是**正确**的方向：
     * 用户看不见面板时，任何「仍按着」的状态都只会在后端打字。
     */
    private fun releaseAllKeys(reason: String) {
        val s = session
        val hadKeys = remoteKeys.anyHeld()
        remoteKeys.clear()
        if (s == null) return
        inputExecutor.execute {
            try {
                s.sendRelease()
                Log.i("NYCDESK", "kb_release_all reason=" + reason + " had_keys=" + hadKeys)
            } catch (e: Exception) {
                Log.i("NYCDESK", "kb_release_all reason=" + reason + " failed=" + (e.message ?: "?"))
            }
        }
        // 远端已经全抬了，本地的锁存显示必须跟着清，否则界面在骗人。
        modifierState.releaseAll()
        refreshLatchedKeys()
        refreshMouseButtons()
    }

    /**
     * 诊断读数的开关：顶上那条调试读数 + 详情抽屉里的连接详情块。
     *
     * 它**不改变哪块面板开着**（那是 [SessionOverlay] 的事）：想看读数就开，嫌它吵就关。
     * 改前两者共用一个可见性，于是「想看图就得忍着信息条」—— 这一版把两件事拆干净了。
     */
    private fun toggleDiag() {
        diagReadout = diagReadout.toggled()
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
            .putBoolean(KEY_DIAG_READOUT, diagReadout.on)
            .apply()
        applyDiagReadout()
        Log.i("NYCDESK", "diag_readout=" + diagReadout.on)
    }

    /** 诊断读数的落地：调试条与详情块一起跟着这一个状态走，不各记一份。 */
    private fun applyDiagReadout() {
        if (::statusStrip.isInitialized) {
            statusStrip.visibility = if (diagReadout.on) View.VISIBLE else View.GONE
        }
        diagInfoBlock?.visibility = if (diagReadout.on) View.VISIBLE else View.GONE
        setDockRowValue(SessionDock.ROW_DIAG, if (diagReadout.on) "开" else "关")
        refreshSettings()
        setDockRowContentDescription(
            SessionDock.ROW_DIAG,
            "诊断读数：顶上那条调试读数与详情里的连接详情（当前" +
                (if (diagReadout.on) "开" else "关") + "，点一下切换）",
        )
    }

    /** 记住的开关；读坏了就回到默认（开），不让界面因为一条坏配置起不来。 */
    private fun loadDiagReadout(): DiagReadout = DiagReadout(
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
            .getBoolean(KEY_DIAG_READOUT, DiagReadout().on),
    )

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
        val fileWindow = buildFileSheet()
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

    /**
     * 摄像头浮窗（第二路视频流 stream_id=1）—— **整个会话唯一的一块画布**。
     *
     * 用户 2026-12-14 两句话定形：先是「需要使用的播放画布是在文件按钮下面」，随后是
     * 「显示画布不是浮动的可移动，也不能进行缩放，所以显示不全」。所以入口留在控制页的通道卡
     * （「文件互传」那一行就是入口），画面本身做成**浮窗**：可拖、可 pinch 缩放、位置与尺寸
     * 持久化、越界自动拉回（几何判据全在 [CameraWindowLayout]，纯 JVM 单测）。
     *
     * 呈现细节（TextureView、底色在父容器、letterbox）都在 [CameraCanvasView] 里 —— 那里有
     * 自己的用例，因为 2026-12-14 一次 `TextureView.setBackgroundColor` 把整个 App 崩在
     * `onCreate` 上，而这条路径原先没有任何测试碰过。
     */
    private fun buildCameraWindow(): View {
        val bar = cameraTitleBarPx()
        val window = FrameLayout(this).apply {
            background = roundedBox(Color.parseColor("#E60D1117"))
            visibility = View.GONE
            contentDescription = "摄像头浮窗"
            isClickable = true
        }
        cameraWindow = window
        window.elevation = dp(24).toFloat()
        window.translationZ = dp(24).toFloat()
        val canvas = CameraCanvasView(
            this,
            onSurfaceAvailable = { surface ->
                // 画布只有一块：SurfaceTexture 可用了、摄像头开着，就该接流 —— 没有第二块面要挑。
                if (mediaSwitches.camera.isOn) launchCameraDecoder(surface)
            },
            onSurfaceGone = { surface -> cameraPlayback.onSurfaceGone(surface) },
        ).apply {
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT,
            ).apply { bottomMargin = bar }
        }
        cameraCanvas = canvas
        window.addView(canvas)

        cameraTitle = TextView(this).apply {
            text = "摄像头"
            textSize = 12f
            setTextColor(Color.parseColor("#C9D1D9"))
            setPadding(dp(8), 0, dp(180), 0)
            gravity = Gravity.CENTER_VERTICAL
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, bar,
            )
        }
        window.addView(cameraTitle)
        window.addView(barButton("截图") { captureCameraScreenshot() }.apply {
            contentDescription = "保存摄像头截图"
            layoutParams = FrameLayout.LayoutParams(dp(44), bar).apply {
                gravity = Gravity.TOP or Gravity.END
                rightMargin = dp(128)
            }
            textSize = 10f
        })
        cameraRecordButton = barButton("录像") { toggleCameraRecording() }.apply {
            contentDescription = "开始或停止摄像头录像"
            layoutParams = FrameLayout.LayoutParams(dp(44), bar).apply {
                gravity = Gravity.TOP or Gravity.END
                rightMargin = dp(84)
            }
            textSize = 10f
        }
        window.addView(cameraRecordButton)
        window.addView(barButton("复位") { resetCameraWindow() }.apply {
            contentDescription = "摄像头浮窗复位：回到默认位置与大小"
            layoutParams = FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, bar).apply {
                gravity = Gravity.TOP or Gravity.END
                rightMargin = bar
            }
            textSize = 11f
        })
        window.addView(TextView(this).apply {
            text = "×"
            textSize = 16f
            gravity = Gravity.CENTER
            setTextColor(Color.parseColor("#F0F6FC"))
            contentDescription = "关闭摄像头（同时关闭被控端摄像头）"
            layoutParams = FrameLayout.LayoutParams(bar, bar).apply {
                gravity = Gravity.TOP or Gravity.END
            }
            setOnClickListener { onCameraWindowClose() }
        })
        attachCameraWindowGestures(window)
        return window
    }

    /** 标题条高度：够放下「复位」与 × 的点击热区，又不白占画面。 */
    private fun cameraTitleBarPx(): Int = dp(32)

    /** 当下可视区（宿主容器的尺寸 + 画面比例 + 标题条）：拖动与缩放都按同一份几何算。 */
    private fun cameraViewport(): CameraViewport =
        CameraViewport(sessionHost.width, sessionHost.height, cameraAspect, cameraTitleBarPx())

    /**
     * 拖动 + pinch：位移换算成交给 [CameraWindowLayout] 的像素，几何与夹取都在那里。
     *
     * × 与「复位」是子 View，会先把事件吃掉，所以拖动/缩放只落在画面与标题条上（正是用户
     * 说的「拖动标题栏/画面」）。
     */
    private fun attachCameraWindowGestures(window: View) {
        val scaleDetector = ScaleGestureDetector(
            this,
            object : ScaleGestureDetector.SimpleOnScaleGestureListener() {
                override fun onScale(detector: ScaleGestureDetector): Boolean {
                    val factor = detector.scaleFactor
                    if (!factor.isFinite() || factor <= 0f) return false
                    cameraWindowPlace = CameraWindowLayout.scale(
                        cameraWindowPlace,
                        factor,
                        cameraViewport(),
                    )
                    placeCameraWindow()
                    return true
                }

                override fun onScaleEnd(detector: ScaleGestureDetector) = persistCameraWindowPlace()
            },
        )
        var lastX = 0f
        var lastY = 0f
        window.setOnTouchListener { _, ev ->
            scaleDetector.onTouchEvent(ev)
            if (scaleDetector.isInProgress) {
                lastX = ev.rawX
                lastY = ev.rawY
                return@setOnTouchListener true
            }
            when (ev.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    lastX = ev.rawX
                    lastY = ev.rawY
                }
                MotionEvent.ACTION_MOVE -> {
                    val dx = (ev.rawX - lastX).toInt()
                    val dy = (ev.rawY - lastY).toInt()
                    lastX = ev.rawX
                    lastY = ev.rawY
                    if (dx != 0 || dy != 0) {
                        cameraWindowPlace = CameraWindowLayout.drag(
                            cameraWindowPlace,
                            dx,
                            dy,
                            cameraViewport(),
                        )
                        placeCameraWindow()
                    }
                }
                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> persistCameraWindowPlace()
            }
            true
        }
    }

    // ================= 远端桌面截图 / 录屏（用户 2026-12-15 明确语义） =================
    //
    // 与摄像头那两枚按钮**不是同一件事**：用户原话「远程画面里面的截图/录像按钮必须是对远程
    // 桌面的录像和截图」。所以这里做的是：
    //   * 截图：从视频 SurfaceView 用 PixelCopy 拷一帧 → PNG（相册 Pictures/NYCDesk）；
    //   * 录屏：把**桌面流**的 H.264 帧直接封装成 MP4（不重编码），重建时先要一颗 IDR，
    //     并把桌面流自己的 SPS/PPS 写进 avcC —— 这正是摄像头录像「放不出来」的 P1 修法。

    /** 桌面截图：PixelCopy 拿 SurfaceView 当前这一帧。 */
    @Suppress("TooGenericExceptionCaught") // MediaStore/IO 的平台异常统一转成可见错误；这里只做保存与提示。
    private fun captureRemoteScreenshot() {
        if (!::videoSurface.isInitialized || videoSurface.width <= 0 || videoSurface.height <= 0) {
            showError("桌面画面尚未就绪，无法截图")
            return
        }
        val bitmap = Bitmap.createBitmap(videoSurface.width, videoSurface.height, Bitmap.Config.ARGB_8888)
        val handler = Handler(Looper.getMainLooper())
        PixelCopy.request(
            videoSurface,
            bitmap,
            { result ->
                if (result != PixelCopy.SUCCESS) {
                    bitmap.recycle()
                    showError("桌面截图失败（PixelCopy=$result）")
                    return@request
                }
                Thread({
                    try {
                        val uri = CameraScreenshotStore.save(this, bitmap, source = "screen")
                        runOnUiThread {
                            Toast.makeText(this, "桌面截图已保存：$uri", Toast.LENGTH_LONG).show()
                        }
                    } catch (error: Throwable) {
                        runOnUiThread { showError("截图保存失败：${error.message ?: error.javaClass.simpleName}") }
                    } finally {
                        bitmap.recycle()
                    }
                }, "nycdesk-desktop-screenshot").start()
            },
            handler,
        )
    }

    /** 桌面录屏：开始 / 停止。 */
    @Suppress("TooGenericExceptionCaught")
    private fun toggleScreenRecording() {
        val current = screenRecorder
        if (current != null) {
            if (current.isFinalizing) {
                Toast.makeText(this, "上一段桌面录屏仍在封装，请稍候", Toast.LENGTH_SHORT).show()
                return
            }
            current.stop()
            Toast.makeText(this, "正在完成 MP4 封装…", Toast.LENGTH_SHORT).show()
            return
        }
        val size = remoteVideoSize
        val sets = desktopSets.snapshot()
        if (size == null || sets == null) {
            // 参数集来自流内 SPS/PPS；没等到就主动要一颗 IDR，顺带把参数集带过来。
            requestKeyframe()
            showError("桌面画面或 H.264 参数集尚未就绪，已请求关键帧；画面更新后请再试")
            return
        }
        try {
            screenRecorder = H264Mp4Recorder(
                this, size.width, size.height, sets.sps, sets.pps, H264Mp4Recorder.Kind.SCREEN,
            ) { uri, error ->
                runOnUiThread {
                    screenRecorder = null
                    if (error != null) showError(error)
                    else Toast.makeText(this, "桌面录屏已保存：$uri", Toast.LENGTH_LONG).show()
                }
            }
            // 录制从 GOP 中间开始时，第一帧必须是 IDR 才会入库——立刻向宿主要一颗，
            // 不等下一个 GOP 边界（这条请求宿主按 stream_id 分派给桌面编码器）。
            requestKeyframe()
            Toast.makeText(this, "开始录制远端桌面", Toast.LENGTH_SHORT).show()
        } catch (error: Throwable) {
            screenRecorder = null
            showError("无法开始录屏：${error.message ?: error.javaClass.simpleName}")
        }
    }

    @Suppress("TooGenericExceptionCaught") // MediaStore/IO 的平台异常统一转成可见错误；这里只做保存与提示。
    private fun captureCameraScreenshot() {
        if (!::cameraCanvas.isInitialized || !mediaSwitches.camera.isOn) {
            showError("摄像头当前没有画面，无法截图")
            return
        }
        val bitmap = cameraCanvas.textureView.getBitmap()
        if (bitmap == null) {
            showError("摄像头画面尚未就绪，无法截图")
            return
        }
        Thread({
            try {
                val uri = CameraScreenshotStore.save(this, bitmap)
                runOnUiThread {
                    Toast.makeText(this, "截图已保存：$uri", Toast.LENGTH_LONG).show()
                }
            } catch (error: Throwable) {
                runOnUiThread { showError("截图保存失败：${error.message ?: error.javaClass.simpleName}") }
            } finally {
                bitmap.recycle()
            }
        }, "nycdesk-camera-screenshot").start()
    }

    @Suppress("TooGenericExceptionCaught") // MediaMuxer/MediaStore 的平台异常统一转换为可见错误。
    private fun toggleCameraRecording() {
        val current = cameraRecorder
        if (current != null) {
            current.stop()
            cameraRecorder = null
            cameraRecordingToken = null
            updateCameraRecordButton()
            Toast.makeText(this, "正在完成 MP4 文件封装…", Toast.LENGTH_SHORT).show()
            return
        }
        val size = cameraLastSize
        val sets = session?.cameraSets
        if (!mediaSwitches.camera.isOn || size == null || sets == null) {
            showError("摄像头画面或 H.264 参数集尚未就绪，请等待画面稳定后再录像")
            return
        }
        try {
            val token = Any()
            cameraRecordingToken = token
            cameraRecorder = H264Mp4Recorder(
                this, size.width, size.height, sets.sps, sets.pps, H264Mp4Recorder.Kind.CAMERA,
            ) { uri, error ->
                runOnUiThread {
                    // 旧录像的异步封装回调不能清掉用户随后启动的新录像。
                    if (cameraRecordingToken === token) {
                        cameraRecordingToken = null
                        cameraRecorder = null
                        updateCameraRecordButton()
                    }
                    if (error != null) showError(error)
                    else Toast.makeText(this, "摄像头录像已保存：$uri", Toast.LENGTH_LONG).show()
                }
            }
            updateCameraRecordButton()
            Toast.makeText(this, "开始录制摄像头视频（不含桌面画面和声音）", Toast.LENGTH_SHORT).show()
        } catch (error: Throwable) {
            cameraRecorder = null
            cameraRecordingToken = null
            updateCameraRecordButton()
            showError("无法开始录像：${error.message ?: error.javaClass.simpleName}")
        }
    }

    private fun updateCameraRecordButton() {
        if (::cameraRecordButton.isInitialized) {
            cameraRecordButton.text = when {
                cameraRecorder?.isFinalizing == true -> "封装中…"
                cameraRecorder != null -> "停止"
                else -> "录像"
            }
            cameraRecordButton.isEnabled = cameraRecorder?.isFinalizing != true
            cameraRecordButton.contentDescription = if (cameraRecorder == null) "开始摄像头录像" else "停止摄像头录像"
        }
    }

    private fun resetCameraWindow() {
        cameraWindowPlace = CameraWindowLayout.defaultPlace()
        placeCameraWindow()
        persistCameraWindowPlace()
    }

    /** 浮窗的 ×：关掉被控端摄像头（不是"收起窗口"——画面没了但摄像头还亮着是最坏的状态）。 */
    private fun onCameraWindowClose() {
        val reason = mediaSwitches.toggleCamera(session)
        Log.i(TAG, "camera_window_close phase=" + mediaSwitches.camera.phase + " reason=" + (reason ?: "-"))
        if (reason != null) showError(reason) else clearErrorIfMedia()
        applyMediaUi()
    }

    private fun loadCameraWindowPlace(): CameraWindowPlace {
        val prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
        return CameraWindowLayout.decode(
            prefs.getFloat(KEY_CAMERA_WINDOW_X, -1f),
            prefs.getFloat(KEY_CAMERA_WINDOW_Y, -1f),
            prefs.getFloat(KEY_CAMERA_WINDOW_W, -1f),
        )
    }

    private fun persistCameraWindowPlace() {
        if (cameraWindowPlace.widthFraction <= 0f) return
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
            .putFloat(KEY_CAMERA_WINDOW_X, cameraWindowPlace.leftFraction)
            .putFloat(KEY_CAMERA_WINDOW_Y, cameraWindowPlace.topFraction)
            .putFloat(KEY_CAMERA_WINDOW_W, cameraWindowPlace.widthFraction)
            .apply()
    }

    /** 按当前摆放（比例）与会话层尺寸摆浮窗；夹过之后把比例写回，下一次排版从合法值开始。 */
    private fun placeCameraWindow() {
        if (!::cameraWindow.isInitialized || !::sessionHost.isInitialized) return
        if (cameraWindow.visibility != View.VISIBLE) return
        if (sessionHost.width <= 0 || sessionHost.height <= 0) return
        val rect = CameraWindowLayout.rect(cameraWindowPlace, cameraViewport())
        if (rect.isEmpty) return
        cameraWindow.layoutParams = FrameLayout.LayoutParams(rect.width, rect.height).apply {
            leftMargin = rect.left
            topMargin = rect.top
        }
        cameraWindowPlace = CameraWindowPlace(
            leftFraction = rect.left.toFloat() / sessionHost.width,
            topFraction = rect.top.toFloat() / sessionHost.height,
            widthFraction = rect.width.toFloat() / sessionHost.width,
        )
    }

    /**
     * 浮窗的显隐与接流：**唯一**入口，状态从 [MediaSwitches.camera] 推（界面不自己攒一份）。
     *
     * 每次进入「开着」都要把计时与读数归零：上一轮的首帧兜底/问题文案属于上一轮，
     * 留着会让第二轮一开就说「4 秒没有画面」。位置与尺寸从持久化读回，所以「下次打开还是
     * 上次摆的样子」。
     */
    private fun applyCameraWindow() {
        if (!::cameraWindow.isInitialized) return
        val on = mediaSwitches.camera.isOn
        val wasVisible = cameraWindow.visibility == View.VISIBLE
        if (on && !wasVisible) {
            cameraStartedAtMs = SystemClock.elapsedRealtime()
            cameraFirstFrame = false
            cameraShownFrames = 0
            cameraLastSize = null
            cameraProblem = ""
            lastCameraFrames = session?.cameraFrames ?: 0L
            cameraWindowPlace = loadCameraWindowPlace()
            cameraWatchHandler.removeCallbacks(cameraWatchTick)
            cameraWatchHandler.postDelayed(cameraWatchTick, CAMERA_WATCH_TICK_MS)
        }
        cameraWindow.visibility = if (on) View.VISIBLE else View.GONE
        if (!on) {
            cameraStartedAtMs = 0
            cameraRecorder?.stop()
            cameraRecorder = null
            cameraRecordingToken = null
            updateCameraRecordButton()
            // 停流 = 这一路的边界：把缓存的参数集一起清掉（与 `VideoReceivePath.release` 同一条
            // 纪律）。被控端下一次可能换分辨率/换设备，按上一场那套 SPS configure 出来的解码器
            // 尺寸与切分都是错的 —— 那比「没有参数集」更糟（COL-264）。
            cameraPlayback.release()
            session?.resetCameraSets()
            cameraWatchHandler.removeCallbacks(cameraWatchTick)
            return
        }
        placeCameraWindow()
        // 摄像头窗口在桌面视频和控制页之上；SurfaceView 的媒体层级由 buildStage 明确设定。
        cameraWindow.bringToFront()
        // 浮窗刚变可见时 SurfaceTexture 还没建好（`onSurfaceTextureAvailable` 随后才来）：
        // 已经有效就直接绑。已有解码器时不重建（判据在 [CameraSurfaceGate]）。
        val surface = cameraCanvas.surface
        if (surface != null &&
            CameraSurfaceGate.shouldLaunch(
                panelVisible = on,
                surfaceValid = surface.isValid,
                hasDecoder = cameraPlayback.hasDecoder(),
            )
        ) {
            launchCameraDecoder(surface)
        }
    }

    private val cameraWatchHandler = Handler(Looper.getMainLooper())

    /**
     * 画布自己的 1 秒节拍：首帧兜底 + 实测帧率。
     *
     * 为什么必须挂在画布这一侧：改前首帧兜底只跑在画面页的每秒节拍里，于是用户停在控制页、
     * 画布黑着的时候，日志里**一行都没有**（2026-12-14 现场：两次 `control_tap=camera`，
     * 没有 `camera_first_frame`，也没有 `camera_no_frame`）。
     */
    private val cameraWatchTick = object : Runnable {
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

    private val CAMERA_WATCH_TICK_MS = 1_000L

    /** 给摄像头画布接一个解码器（与桌面那一块同一个 [VideoDecoder]，只是 Surface 不同）。 */
    private fun launchCameraDecoder(surface: android.view.Surface) {
        runOnUiThread {
            if (!connected || !::cameraCanvas.isInitialized) return@runOnUiThread
            if (!mediaSwitches.camera.isOn) return@runOnUiThread
            val created = cameraPlayback.onSurfaceReady(surface) {
                VideoDecoder(
                    surface = surface,
                    onFirstFrame = {
                        cameraFirstFrame = true
                        cameraProblem = ""
                        mediaSwitches.camera.noteProblem("")
                        Log.i(
                            TAG,
                            "camera_first_frame frames=" + cameraShownFrames +
                                " delivered=" + cameraPlayback.framesDelivered +
                                " size=" + (cameraLastSize?.let { it.width.toString() + "x" + it.height }
                                    ?: "unknown"),
                        )
                        runOnUiThread { applyMediaUi() }
                    },
                    onError = { message ->
                        cameraProblem = CameraProblemText.reason(
                            hasDecoder = true,
                            framesSeen = cameraShownFrames,
                            decoderError = message,
                        )
                        Log.w(TAG, "camera_decoder_failed reason=$message")
                        runOnUiThread {
                            mediaSwitches.camera.noteProblem(cameraProblem)
                            showError(cameraProblem)
                            applyMediaUi()
                        }
                    },
                    onVideoSizeChanged = { size ->
                        if (size.width > 0 && size.height > 0) {
                            val previousSize = cameraLastSize
                            cameraLastSize = size
                            if (previousSize != null && previousSize != size && cameraRecorder != null) {
                                cameraRecorder?.stop()
                                cameraRecorder = null
                                cameraRecordingToken = null
                                runOnUiThread {
                                    updateCameraRecordButton()
                                    Toast.makeText(this, "摄像头分辨率发生变化，已停止当前录像；请重新开始以生成完整视频。", Toast.LENGTH_LONG).show()
                                }
                            }
                            runOnUiThread {
                                cameraAspect = size.width.toFloat() / size.height.toFloat()
                                cameraCanvas.applyVideoSize(size.width, size.height)
                                placeCameraWindow()
                            }
                        }
                    },
                    // 闸门在等 IDR 时向对端要**摄像头那一路**的一颗（NYCD-256）：不问的话
                    // 只能等下一个 GOP（2 秒），而现场是那块解码器一个 IDR 都没等到。
                    onWaitingForIdr = { session?.onCameraWaitingForIdr() },
                    // 提示值取被控端摄像头的默认格式：模拟机的软解会把提示值当真实尺寸报一次，
                    // 用 1920x1080 提示会让 4:3 的画面按 16:9 摆（脸被拉宽）。
                    hintWidth = 640,
                    hintHeight = 480,
                    // 摄像头这一路**自己**的参数集（不是桌面那份）：中途新建的解码器要能
                    // 在 configure 时就拿到 SPS/PPS，不靠对端下一颗 IDR 重发（COL-264/NYCD-256）。
                ).apply { diagLabel = "camera" }.withParameterSets(session?.cameraSets).also { it.start() }
            }
            if (created) {
                // 「有没有画面」要能从日志分辨：绑的是哪一块 Surface、之前已经交付了几帧。
                // 2026-12-14 的现场里这两样都读不出来，只能靠猜。
                Log.i(
                    TAG,
                    "camera_decoder_bind surface=" + System.identityHashCode(surface) +
                        " canvas=" + (cameraCanvas.surface?.let { System.identityHashCode(it) } ?: 0) +
                        " delivered=" + cameraPlayback.framesDelivered +
                        " in=" + cameraPlayback.framesIn,
                )
            }
        }
    }

    /**
     * 首帧兜底：被控端答应了 `Streaming` 不等于帧到了主控端。
     *
     * 用户 2026-12-09 报的正是「点了没画面」—— 那一刻界面上的画布是空的、没有任何解释。
     * 这里按时间判（与桌面的 [FirstFrameWatchdog] 同一条纪律）：等不到就说等不到，
     * 并把原因挂到控制页「摄像头」那一行的副标题上（画布自己没有文字位）。
     *
     * 节拍由 [cameraWatchTick] 驱动：它跟着画布而不是跟着画面页 —— 2026-12-14 的现场
     * 正是「停在控制页、画布黑着」，而这一支从来没跑过。
     */
    private fun watchCameraFirstFrame() {
        if (cameraStartedAtMs <= 0L || cameraFirstFrame) return
        val waited = SystemClock.elapsedRealtime() - cameraStartedAtMs
        if (waited < CAMERA_FIRST_FRAME_MS) return
        // 四种「没有画面」的成因各说各的（见 CameraProblemText）：这句话要能指向唯一下一跳。
        val problem = CameraProblemText.reason(
            hasDecoder = cameraPlayback.hasDecoder(),
            framesSeen = session?.cameraFrames ?: 0L,
        )
        if (cameraProblem == problem) return
        cameraProblem = problem
        // 画布没有文字位了：这句话落在控制页「摄像头」那一行的副标题上（唯一的读数位）。
        mediaSwitches.camera.noteProblem(problem)
        // 装配器收到的**整帧数**与**真交给解码器的帧数**要一起打：assembled>0 而 delivered=0
        // 说明帧在半路被丢掉（没有解码器 / 分发判据）；两者都 >0 才是码流或解码器的问题。
        // 2026-12-14 的现场只有前者，于是谁也说不清那块黑画布里缺了哪一跳。
        Log.w(
            TAG,
            "camera_no_frame waited_ms=" + waited +
                " assembled_frames=" + (session?.cameraFrames ?: 0L) +
                " delivered=" + cameraPlayback.framesDelivered +
                " decoder=" + cameraPlayback.hasDecoder() +
                " reason=" + problem,
        )
        applyMediaUi()
    }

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

    /**
     * 被控端：本端暂不支持（Android 没有被控端实现）。
     *
     * 改前这里只有一个灰图标 +「暂未开发」，用户既不知道是「没做」还是「坏了」，也不知道该去哪。
     * 现在把它说成产品事实：缺什么、这一端能做什么、要用被控端该去哪，并给一条能点的回路。
     * 文案与主控页的能力说明同源（[ConnectScreen]），不另写一套。
     */
    /** 带标签的输入框（服务器表单、详情里的框）：与 `ui.field` 同一套令牌，对话框里也是浅色。 */
    private fun labeledInput(parent: LinearLayout, label: String, hint: String): EditText {
        parent.addView(TextView(this).apply {
            text = label
            setTextSize(TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.nyc_text_small))
            setTextColor(ui.color(R.color.nyc_text_muted))
        })
        return EditText(this).apply {
            this.hint = hint
            setTextSize(TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.nyc_text_body))
            setTextColor(ui.color(R.color.nyc_text))
            setHintTextColor(ui.color(R.color.nyc_text_weak))
            isSingleLine = true
            background = getDrawable(R.drawable.bg_field)
            setPadding(dp(10), dp(8), dp(10), dp(8))
            minHeight = dp(38)
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply { setMargins(0, dp(2), 0, dp(10)) }
            parent.addView(this)
        }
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
     * 锁存键的唯一入口（工具条「按住左键 / 按住中键」，以及浮动面板上的左/中/右）。
     *
     * 状态只在 [mouseButtons] 里，这里只做三件事：把状态机算出的帧**按序**发出去、
     * 刷新两个界面、以及在没有会话时拒绝改状态 —— 否则界面会显示「已按住」而远端
     * 什么都没收到，用户下一次点击就会变成拖拽。
     *
     * 互斥（先松开另一个键）由 [ButtonLatch.toggle] 负责：界面不该自己判断顺序。
     */
    private fun toggleMouseButton(button: String) {
        val s = session
        if (s == null) {
            coordReadout.text = MouseButtons.shortLabel(button) + "锁存：未连接（未发包）"
            return
        }
        val changes = mouseButtons.toggle(button)
        refreshMouseButtons()
        sendButtonChanges(changes, "toggle")
        coordReadout.text = if (mouseButtons.isHeld(button)) {
            MouseButtons.shortLabel(button) + "已按住（在画面上滑动即为拖动）"
        } else {
            MouseButtons.shortLabel(button) + "已松开"
        }
    }

    /**
     * 安全释放：断开 / 断线 / 切后台 / 进导航模式 / 换输入语义 / 页面销毁都走这里。
     *
     * 顺序是「先落状态、再发 up」：up 可能发不出去（socket 已经没了），但本地状态绝不能
     * 停在「按住」—— 下次会话一开始远端就会带着一个按下的键，用户看到的是「一点就变成拖」。
     * 宿主侧 ReleaseAll 是兜底，不依赖它。
     */
    private fun releaseMouseButtons(reason: String) {
        val changes = mouseButtons.release()
        refreshMouseButtons()
        if (changes.isNotEmpty()) sendButtonChanges(changes, reason)
    }

    /** 按序发出状态机算出的帧；一个 runnable 发完整串，顺序不靠线程调度保证。 */
    private fun sendButtonChanges(changes: List<ButtonChange>, reason: String) {
        if (changes.isEmpty()) return
        val s = session ?: return
        val absolute = inputMode == PointerMotionPlanner.Mode.Absolute
        try {
            inputExecutor.execute {
                try {
                    for (change in changes) {
                        if (absolute) {
                            // 绝对模式：落点先声明，再按键（不要依赖移动流的同级抑制）。
                            s.sendClick(lastPoint, change.button, change.down)
                        } else {
                            s.sendButtonPreservingCursor(change.button, change.down)
                        }
                        // 真机验收要「host 收到的 down 数 = up 数」，两侧各自的留痕缺一不可。
                        Log.i(
                            "NYCDESK",
                            "latch button=" + change.button + " down=" + change.down + " reason=" + reason,
                        )
                    }
                    val sent = s.sentCount
                    val echo = s.echoCount
                    runOnUiThread {
                        coordReadout.text =
                            "坐标：(" + lastPoint.x + ", " + lastPoint.y + ")  ·  " +
                                MouseButtons.statusLine(mouseButtons.held) + "  ·  已发送 " + sent +
                                " / 回显 " + echo
                    }
                } catch (e: Exception) {
                    runOnUiThread {
                        // 发不出去就不能假装按住了：状态一并释放，并如实报错。
                        mouseButtons.release()
                        refreshMouseButtons()
                        coordReadout.text = "按键发送失败：" + e.message
                    }
                }
            }
        } catch (e: java.util.concurrent.RejectedExecutionException) {
            // 输入线程已关（正在退出/销毁）：状态已经清过了，这里只需要留痕。
            Log.w(TAG, "latch 发送跳过：输入线程已关闭 reason=" + reason)
        }
    }

    /**
     * 两个界面的刷新只有这一处。
     *
     * 工具条的两颗锁存键与面板的三颗按钮都从 [mouseButtons.held] 推出自己的亮灭 ——
     * 各写一份布尔就会出现「面板说按住了、工具条说松开了」，而那正是用户最先看到的矛盾。
     */
    private fun refreshMouseButtons() {
        val left = MouseButtons.toolbarVisual(MouseButtons.LEFT, mouseButtons.held)
        val middle = MouseButtons.toolbarVisual(MouseButtons.MIDDLE, mouseButtons.held)
        setDockRowValue(SessionDock.ROW_LATCH_LEFT, if (left.latched) "按着" else "松开")
        setDockRowValue(SessionDock.ROW_LATCH_MIDDLE, if (middle.latched) "按着" else "松开")
        setDockRowContentDescription(
            SessionDock.ROW_LATCH_LEFT,
            if (left.latched) "左键锁存中（点一下松开）" else "按住左键（点一下锁存）",
        )
        setDockRowContentDescription(
            SessionDock.ROW_LATCH_MIDDLE,
            if (middle.latched) "中键锁存中（点一下松开）" else "按住中键（点一下锁存）",
        )
        // 面板上的亮灭与中缝指示只从同一个 held 投影出来（视图里没有第二份状态）。
        mousePanel?.renderLatched(mouseButtons.held)
        // 锁存状态同时喂给输入面：按住时在指尖画环，用户才看得见「现在滑动就是拖动」。
        inputPad?.latchedButton = mouseButtons.held
        // 底栏「鼠标」槽在锁存时点亮：用户不用打开面板就知道「现在还按着」。
        setSlotActive(SessionDock.MOUSE, overlay.mouse || mouseButtons.held != null)
        // 真机验收要的是「面板与底栏显示一致」的**现场**：两边都从同一个 held 推出来，
        // 日志里并排摆着，读的人不必信代码。
        Log.i(
            "NYCDESK",
            "latch_state held=" + mouseButtons.held +
                " dock_left=" + (dockRowValues[SessionDock.ROW_LATCH_LEFT]?.text ?: "-") +
                " dock_middle=" + (dockRowValues[SessionDock.ROW_LATCH_MIDDLE]?.text ?: "-") +
                " panel_left_lit=" + MouseButtons.panelVisual(MouseButtons.LEFT, mouseButtons.held).latched +
                " panel_middle_lit=" + MouseButtons.panelVisual(MouseButtons.MIDDLE, mouseButtons.held).latched +
                " panel_right_lit=" + MouseButtons.panelVisual(MouseButtons.RIGHT, mouseButtons.held).latched +
                " status=" + MouseButtons.statusLine(mouseButtons.held),
        )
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
        session?.let { s -> sendControl("切目标屏") { s.requestDisplay(id) } }
        coordReadout.text = "坐标：—  ·  目标屏切换为 $label  ·  已发送 ${session?.sentCount ?: 0} / 回显 ${session?.echoCount ?: 0}"
    }

    /**
     * 切换输入语义（绝对定位 ⇄ 相对位移）。
     *
     * 这个开关改动的是**输入语义**，不只是 UI：
     *   * 绝对定位：指尖位置直接映射成远端落点，光标跟着手指走；
     *   * 相对位移：手指位移乘增益换成远端物理像素，远端光标位置由远端维护。
     *
     * 切换时必须清掉上一模式的残留状态（左键锁存、进行中的手势、亚像素余量、去重基准），
     * 否则会出现「绝对定位里按下左键 → 切到相对位移 → 远端左键永远粘住」，或者
     * 第一帧带着上一段的半像素余量突然多走一行。
     */
    private fun setInputMode(mode: PointerMotionPlanner.Mode) {
        if (inputMode == mode) return
        inputMode = mode
        // 换输入语义 = 换按键帧的落点口径，此刻按着的键继续按着只会在新口径下点错地方。
        releaseMouseButtons("input_mode")
        inputPad?.let { pad ->
            pad.cancelGesture()
            pad.invalidate()
        }
        planner.reset()
        updatePointerGain()
        refreshModeLabel()
        Log.i("NYCDESK", "input_mode=${if (mode == PointerMotionPlanner.Mode.Absolute) "absolute" else "incremental"}")
    }

    private fun refreshModeLabel() {
        val absolute = inputMode == PointerMotionPlanner.Mode.Absolute
        val label = if (absolute) MODE_ABSOLUTE_LABEL else MODE_RELATIVE_LABEL
        setDockRowValue(SessionDock.ROW_MODE, label)
        // 稳定可读标识留在描述末尾（沿用改造前的 mode:direct / mode:touchpad 词表）：
        // E2E 断言模式状态时不依赖文案，脚本不用跟着改。
        setDockRowContentDescription(
            SessionDock.ROW_MODE,
            "指针模式：当前" + label + "，点一下切换到" +
                (if (absolute) MODE_RELATIVE_LABEL else MODE_ABSOLUTE_LABEL) +
                "（mode:" + (if (absolute) "direct" else "touchpad") + "）",
        )
    }

    /**
     * 按输入面尺寸与远端画面尺寸反算相对位移的增益。
     *
     * 口径：手指扫过整块输入面（= 整幅画面），远端光标走过远端画面宽度的 [TOUCHPAD_HALF_SCREEN]
     * ——半幅而不是整幅，是为了留出两倍余量：想点最右边的东西时不必把手指顶到屏幕边缘。
     *
     * 输入面与画面已经合成一块，所以「输入面宽」与「内容宽」在 scale = 1 时相等；
     * 放大之后内容宽变大，同样的手指位移对应更少的远端像素（放大即减速），这也是对的。
     *
     * 无远端尺寸时退回 [PointerMotionPlanner.DEFAULT_GAIN]，至少不会突然要么太飘要么推不动。
     */
    private fun updatePointerGain() {
        val pad = inputPad ?: return
        val remote = remoteVideoSize
        val padWidth = pad.width
        if (remote == null || padWidth <= 0 || pad.height <= 0) {
            planner.gain = PointerMotionPlanner.DEFAULT_GAIN
            return
        }
        val fit = viewport.fit(padWidth.toDouble(), pad.height.toDouble())
        if (fit.isEmpty) {
            planner.gain = PointerMotionPlanner.DEFAULT_GAIN
            return
        }
        // 内容矩形 1px 对应远端 (contentWidth / remoteWidth) 的倒数个物理像素。
        val remotePerScreenPx = remote.width.toDouble() / fit.contentWidth
        planner.gain = (remotePerScreenPx * TOUCHPAD_HALF_SCREEN)
            .coerceIn(MIN_POINTER_GAIN, MAX_POINTER_GAIN)
    }

    /**
     * 发一帧绝对落点。
     *
     * 不更新 coordReadout：移动帧最高 120Hz，每帧往 UI 线程投一次文本会让合成器跟着抖。
     * 读数只在离散事件（按键/滚轮/缩放）上更新，够用。
     */
    private fun sendAbsolute(point: NormalizedPoint) {
        val s = session ?: return
        inputExecutor.execute {
            try {
                s.sendPoint(point)
            } catch (e: Exception) {
                runOnUiThread { coordReadout.text = "落点发送失败：${e.message}" }
            }
        }
    }

    /** 发一帧相对位移（已由误差扩散换算成整数远端像素，两个分量都非 0 或其中之一非 0）。 */
    private fun sendRelative(dx: Int, dy: Int) {
        val s = session ?: return
        inputExecutor.execute {
            try {
                s.sendRelative(dx, dy)
            } catch (e: Exception) {
                runOnUiThread { coordReadout.text = "相对移动发送失败：${e.message}" }
            }
        }
    }

    // ---------- 交互 ----------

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

    private companion object {
        /// 控制页通道行的高度：与系统设置里的开关行同高（Material 开关行 48dp + 一点留白），
        /// 手指点得准，五行也放得下。
        const val LANE_ROW_DP = 56

        /// 远程解锁等待上限：被控端给助手进程 30s（输入 + 等 WTS 判定），这里留 5s 余量。
        /// 比远端预算短会把「其实解锁成功了」报成超时，而超时的处置里包含「已用掉一次机会」。
        const val UNLOCK_TIMEOUT_MS = 35_000L

        /// 服务启停的回包上限：SCM 换状态最长等 10s，再留 2s。
        const val SERVICE_TIMEOUT_MS = 12_000L

        /// PARTIAL 占位诊断读数的刷新间隔：一秒一次，够用户念，也不每帧折腾 UI。
        const val VIDEO_DIAG_TICK_MS = 1_000L

        /// 光标读数（`cursor_rx`）的打点间隔：一秒一行，验收按它读"每秒条数"。
        const val CURSOR_LOG_INTERVAL_MS = 1_000L

        /// 本应用自己的 SharedPreferences（服务器列表、会话 pin、TOFU 记录都在这里）。
        const val PREFS_NAME = "nycdesk"

        /// 用户手填的会话通道 pin（空 = 用端点配置的 session_pins）。
        const val KEY_SESSION_PIN = "session_pin"

        /**
         * 直连身份（每 `host:port` 一条 pin，TOFU + 变了就拒绝）。
         *
         * 与 [KEY_TOFU] 分开：那是「这台信令服务器是谁」，这是「这台被控端是谁」；
         * 两类记录的处置相反（前者可继续、后者必须拒绝），存在一起就会被一个清空动作一起抹掉。
         */
        const val KEY_DIRECT_PIN = "direct_pins"

        /// 上面那条 pin 属于哪个端点（host:port）。换被控端必须换 pin，对账靠它。
        const val KEY_SESSION_PIN_ADDR = "session_pin_addr"

        /**
         * 信令模式上次**成功**使用的配对码（CON-05 信任持久化）：退出重进后预填连接框，
         * 用户点一次连接即可，不再要求重新配对。宿主侧的配对码是持久设置（desktop
         * settings 的 controlled.pairCode），记住的码跨会话仍有效；用户在宿主上改码后
         * 这里会得到「配对码没对上」，重输一次即更新 —— 与换 pin 的处置一致。
         * 直连模式不落这里：它有自己的 pin 簿（KEY_DIRECT_PIN，按 host:port 对账）。
         */
        const val KEY_LAST_PAIR_CODE = "last_pair_code"

        /// 橡皮筋每帧回收比例（9 帧 ≈ 150ms 收干净）。
        const val OVERSCROLL_SETTLE_STEP = 0.35

        /** 诊断读数（顶上调试条 + 详情里的连接详情块）的开关，跨会话记住。 */
        const val KEY_DIAG_READOUT = "diag_readout"
        const val KEY_CAMERA_WINDOW_X = "camera_window_x"
        const val KEY_CAMERA_WINDOW_Y = "camera_window_y"
        const val KEY_CAMERA_WINDOW_W = "camera_window_w"

        /**
         * 四块面板想要的**内容高度**（dp）。真实高度还要被 `SessionDockLayout.sheet` 夹一次：
         * 竖屏最多占画面 55%、横屏最多占可用宽度的 90% —— 抽屉打开时画面还得看得见。
         */
        const val MORE_SHEET_HEIGHT_DP = 420
        const val DETAIL_SHEET_HEIGHT_DP = 380
        const val FILE_SHEET_HEIGHT_DP = 340

        /** SAF 选文件的活动结果码（只在本 Activity 内用，取一个不会与系统请求撞的值）。 */
        const val REQ_PICK_FILE = 0x4A21

        /// 屏幕录制授权（被控端；MediaProjection 的系统对话框）。
        const val REQ_MEDIA_PROJECTION = 0x4A22

        // 1 秒一次：读数要「现在」的值，比这更快只是在刷屏（没有帧时也不会更新，因为
        // 帧率本来就来自帧）。
        const val INFO_REFRESH_MS = 1000L


        /// 保存的服务器列表 + 上次选中的那台（JSON；[ServerBook] 是格式的唯一权威）。
        const val KEY_SERVER_BOOK = "server_book"

        /// 保存的直连目标 + 上次选中的那台（JSON；[DirectTargetBook] 是格式的唯一权威）。
        const val KEY_DIRECT_TARGETS = "direct_targets"

        /// 连接历史（JSON；[ConnectionHistory] 是格式的唯一权威，最多 50 条）。
        const val KEY_CONNECTION_HISTORY = "connection_history"

        /// 被用户忽略的建议值地址（端点配置还在给，但不再显示、不再兜底）。
        const val KEY_IGNORED_SUGGESTION = "ignored_suggested_addr"

        /// 服务器身份（TOFU）记录（JSON；[TofuStore] 是格式的唯一权威）。
        const val KEY_TOFU = "tofu_identities"
        const val KEY_TOFU_CORRUPT_BACKUP = "tofu_identities_corrupt_backup"

        /// 连接页「详情」是否展开（默认收起：pin / 端点 / 诊断不占主界面）。

        /// 没有服务器可连时的提示：必须同时给出两条能照着做的路。
        const val NO_SERVER_HINT = "还没有可用的服务器：粘贴「配对码@主机:端口」，或点上面「服务器」添加一台"

        /// 滚轮灵敏度（Float，0.5–3.0）。
        const val KEY_WHEEL_SENSITIVITY = "wheel_sensitivity"

        /** 主控端直连的默认端口（设置 → 主控端 → 默认端口）。 */
        const val KEY_DEFAULT_PORT = "default_port"
        const val DEFAULT_DIRECT_PORT = 7812

        /// 灵敏度滑杆每一单位对应几档（0.05 一档：0.5–3.0 是 50 档，手指够分）。
        const val SENSITIVITY_STEPS_PER_UNIT = 20f

        /// 缩放按钮每一档的倍数（＋ / −）。
        const val ZOOM_STEP_FACTOR = 1.25

        /// 松手时离边缘多近才吸边（dp）：只有「真的到边了」才吸，其余按放手的位置停。
        const val TOOLBAR_SNAP_DP = 8

        /// 鼠标面板的拖动判定阈值：小于它算轻点（轻点交给面板自己的热区）。
        const val DRAG_SLOP_DP = 8

        /// 鼠标面板的位置与展开态（与工具条同一套归一化格式）。
        const val KEY_MOUSE_PANEL_ANCHOR = "mouse_panel_anchor"

        /// 键盘面板的位置（COL-265，同一套归一化格式）。「复位」把它写回默认值。
        const val KEY_KEYBOARD_PANEL_ANCHOR = "keyboard_panel_anchor"

        /// 底栏的位置（归一化）。默认右下角 = 改前「贴底 / 贴右」的同一个位置，
        /// 所以老用户升级后看到的还是那条贴着边缘的底栏，只是现在可以拖走（用户 2026-12-05）。
        const val KEY_DOCK_ANCHOR = "dock_anchor"

        val DOCK_ANCHOR_DEFAULT = ToolbarAnchor(1.0, 1.0)

        /**
         * 面板默认落在右侧中下、**收起**：它盖住画面的面积比工具条大得多，
         * 用户第一次进会话该看到的是画面，而不是一块挡在中间的控制块。
         */
        val PANEL_ANCHOR_DEFAULT = ToolbarAnchor(1.0, 0.62, collapsed = true)

        /// 绝对定位语义的按钮文案（默认档）：手指落在画面哪一点，远端光标就去哪一点。
        const val MODE_ABSOLUTE_LABEL = "绝对定位"

        /// 相对位移语义的按钮文案（精修档）：手指走多少，光标走多少。
        const val MODE_RELATIVE_LABEL = "触摸板"

        /// 相对位移意图：手指扫过整幅画面 ≈ 光标扫过远端画面的这一比例。
        const val TOUCHPAD_HALF_SCREEN = 0.5

        /// 通知权限请求码（API 33+）。结果不影响会话：拒绝也能开会话，只是保活差一档。
        const val REQUEST_NOTIFICATIONS = 0x4E59

        /// 增益下限：再低就"推不动"，手要拖出屏幕才到屏幕边。
        const val MIN_POINTER_GAIN = 0.25

        /// 增益上限：再高就"太飘"，1px 手抖光标跳十几个像素，点不中。
        const val MAX_POINTER_GAIN = 8.0

    }

    /**
     * 发送一次完整击键（锁存修饰键 down → 键 down/up → 修饰键逆序 up）。
     *
     * 为什么同一个 executor 排队：与「发送」那份文本共用单线程，保证「先打字后按回车」
     * 的顺序。若回车走别的线程，可能抢在最后一个字符前面到达远端。
     *
     * 动作序列在 UI 线程算好再入队：用户点按钮那一刻看到的锁存状态，就是他期望发出的
     * 状态。放进 executor 里算，可能已经被后来的点击改掉了。
     */
    private fun sendSpecialKey(key: KeyboardPad.Key) {
        val s = session
        if (s == null) {
            coordReadout.text = "键盘：${key.label}（未连接，未发包）"
            return
        }
        // needsShift：字符键自己带着「要不要 Shift」（`!` 这类），由 strokeActions 在这一次
        // 击键里临时按下/抬起 Shift —— 与粘滞锁存互不干扰（锁存的修饰键照旧生效）。
        val keys = TextDiffPlanner.strokeActions(
            key.scanCode,
            modifierState.lockedScanCodes,
            needsShift = key.needsShift,
        )
        // 这一击已经把锁存的修饰键展开成 down→键→up 了一整组，锁存随之作废（见
        // ModifierState.releaseAfterStroke）：留着的话，接下来每个字都会带上 Ctrl。
        modifierState.releaseAfterStroke()
        refreshLatchedKeys()
        inputExecutor.execute {
            try {
                for (action in keys) {
                    s.sendKey(action.scanCode, down = action.down, modifiers = action.modifiers)
                    remoteKeys.note(action.scanCode, action.down)
                }
            } catch (e: Exception) {
                runOnUiThread { coordReadout.text = "按键 ${key.label} 发送失败：${e.message}" }
                releaseAllKeys("key_send_failed")
            }
        }
    }

    /**
     * 粘滞修饰键开关：按一下锁存、再按一下释放。
     *
     * 锁存状态只影响后续击键，本身不发包——所以断线时点它也不会有「未发包」的假失败，
     * 锁存与否是纯本地状态，重连后立刻生效。
     */
    private fun toggleModifierKey(key: KeyboardPad.Key) {
        val locked = modifierState.toggle(key.scanCode)
        refreshLatchedKeys()
        coordReadout.text = if (locked) {
            "键盘：${key.label} 已锁存（接下来每次发送都带 ${key.label}，整段文字也会变成快捷键）"
        } else {
            "键盘：${key.label} 已释放"
        }
    }

    /** 锁存可视化：面板上的 Ctrl/Alt 填充强调色，未锁存时是常态底（一眼看得出谁按着）。 */
    private fun refreshLatchedKeys() {
        keyboardPanel?.pad?.refreshLatches(modifierState.lockedScanCodes)
    }

    /** 断开/重连时清掉锁存：跨会话残留会让下一个被控端莫名其妙收到带 Ctrl 的按键。 */
    private fun resetModifierLatch() {
        modifierState.releaseAll()
        refreshLatchedKeys()
    }

    /**
     * 投递一块文本：动作由 [TextDiffPlanner] 算好（含锁存修饰键的展开），这里只按顺序写 socket。
     *
     * 异常原样抛给 [KeyboardComposer.send]：它才知道这一块算不算发出去了。会话不在时抛
     * 而不是静默返回，是为了让「未连接」也走失败提示那条路（用户点发送后必须有回音）。
     */
    private fun deliverKeyboardChunk(s: SessionClient?, chunk: KeyboardComposer.Chunk) {
        val client = s ?: throw IllegalStateException("会话未连接")
        try {
            for (action in chunk.actions) {
                when (action) {
                    is TextDiffPlanner.Action.Key -> {
                        client.sendKey(action.scanCode, down = action.down, modifiers = action.modifiers)
                        remoteKeys.note(action.scanCode, action.down)
                    }
                    is TextDiffPlanner.Action.Text -> client.sendText(action.text, action.replaceLen)
                }
            }
        } catch (e: Exception) {
            // 一条发不出去就说明通道不可信：这条 down 可能已经到了一半，远端会开始无限重复。
            releaseAllKeys("kb_send_failed")
            throw e
        }
    }

    /**
     * 直连（不经信令）的入口：**下拉选中的那一台** + 配对码 → [DirectLink]。
     *
     * 连接目标只有一处来源（NYCD-186 简化：地址/端口输入框已删除）。两个地方描述同一件事时，
     * 用户会以为必须再填一遍，而真正连的又是框里的值 —— 迟早对不上。
     */
    private fun attemptDirectConnect(simulated: Boolean) {
        val target = directBook.selectedTarget()?.asTarget() ?: run {
            showError(
                if (directBook.targets.isEmpty()) {
                    DirectTargetListModel.NEED_SAVED
                } else {
                    DirectTargetListModel.NEED_SELECTED
                },
            )
            return
        }
        val code = ConnectCode.normalize(directCodeInput.text.toString())
        if (code.isEmpty()) {
            showError("请输入配对码：${ConnectCode.expectedForm()}")
            return
        }
        if (!ConnectCode.isValid(code)) {
            showError("配对码格式不对（${ConnectCode.display(code)}）：${ConnectCode.expectedForm()}")
            return
        }
        directCodeInput.setText(code)
        if (simulated) {
            // 预览同样要有地址可显示：不静默用内置地址顶替。
            enterSimulatedSession(target.host, target.port)
            return
        }
        startDirectConnect(target, code)
    }

    /**
     * 直连的握手线程：核实身份 → （首次）用户确认 → 建会话。
     *
     * 重试只走白名单（见 [DirectLink.retriable]）：只有超时与不可达会再试一次 —— 现场是宿主
     * 刚重启、监听已经在 listen 但 accept 循环还没回来，第一次连接撞在启动空白里。身份类的
     * 失败（证书变了、pin 不匹配、配对码错）一次都不重试，否则会把它们洗成「连接超时」
     * （NYCD-34 的老病）。
     */
    private fun startDirectConnect(target: DirectAddress.Target, code: String) {
        busy = true
        errorText.visibility = View.GONE
        connectStage = ConnectStage.PREPARE
        connectStatus.text = ConnectProgress.progress(ConnectStage.PREPARE, target.addr)
        connectStatus.visibility = View.VISIBLE
        sessionEndpoint = target.addr
        connectWentBackground = false
        // 设置页那张「主控端」卡删掉之后，默认端口改由主控页就地记：这次用的端口就是下次的预填值。
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
            .putInt(KEY_DEFAULT_PORT, target.port)
            .apply()
        applyEffects(lifecycle.beginConnect())
        requestNotificationPermission()
        renderState()

        Thread {
            try {
                val outcome = DirectLink.open(
                    target,
                    code,
                    directPins,
                    connectFactory,
                    onStage = { stage ->
                        setConnectStage(
                            if (stage == DirectLink.Stage.IDENTITY) ConnectStage.IDENTITY else ConnectStage.CHANNEL,
                            target.addr,
                        )
                    },
                ) { verdict, addr ->
                    askDirectIdentityConfirmation(verdict, addr)
                }
                when (outcome) {
                    is DirectLink.Outcome.Refused ->
                        runOnUiThread { failDirectConnect(outcome.message, outcome.detail) }

                    is DirectLink.Outcome.Connected -> {
                        val opened = outcome.opened
                        setConnectStage(ConnectStage.FIRST_FRAME, target.addr)
                        val echo = opened.client.startEchoLoop(
                            onEcho = { text -> runOnUiThread { onEchoReceived(text) } },
                            onError = { e ->
                                val detail = e.message ?: e.javaClass.simpleName
                                // 带上异常本体：读循环一死会话就哑了，而这里原先只留类名与 message，
                                // 栈和出错位置全丢 —— 一条格式串写错就会让现场只剩「died: xxx: yyy」。
                                Log.w(TAG, "direct session read loop died: ${e.javaClass.simpleName}: $detail", e)
                                runOnUiThread { if (connected) applyEffects(lifecycle.sessionDied(detail)) }
                            },
                        )
                        runOnUiThread {
                            rememberConnection(
                                target.addr,
                                ConnectionHistory.Mode.DIRECT,
                                ConnectionHistory.Result.SUCCESS,
                            )
                            signaling = null
                            session = opened.client
                            echoThread = echo
                            attachFileTransfer(opened.client)
                            enterRealSession(
                                target.host,
                                target.port,
                                sig = null,
                                ping = null,
                                lookup = null,
                                candidate = null,
                                directOpened = opened,
                            )
                        }
                    }
                }
            } catch (e: Exception) {
                runOnUiThread {
                    failDirectConnect(e.message ?: e.javaClass.simpleName, DirectLink.describe(e))
                }
            }
        }.apply { name = "nycdesk-direct"; isDaemon = true }.start()
    }

    /** 首次连接的确认框：显示指纹前 8 组，并明写「以后变了就拒绝」。 */
    private fun askDirectIdentityConfirmation(
        verdict: DirectPin.Verdict.FirstUse,
        target: DirectAddress.Target,
    ): Boolean {
        if (isFinishing || isDestroyed) return false
        val answered = CountDownLatch(1)
        val accepted = AtomicBoolean(false)
        runOnUiThread {
            if (isFinishing || isDestroyed) {
                answered.countDown()
                return@runOnUiThread
            }
            AlertDialog.Builder(this)
                .setTitle("首次连接 ${target.addr}")
                .setMessage(
                    DirectPin.firstUseMessage(target.addr, DirectPin.fingerprint(verdict.presented)),
                )
                .setPositiveButton("信任并连接") { _, _ ->
                    accepted.set(true)
                    answered.countDown()
                }
                .setNegativeButton("取消") { _, _ -> answered.countDown() }
                .setOnCancelListener { answered.countDown() }
                .show()
        }
        // 用户可能锁屏走开：等太久就当取消 —— 握手线程不能永远挂着。
        answered.await(2, TimeUnit.MINUTES)
        return accepted.get()
    }

    /** 直连失败：主界面只放一句人话，技术细节进连接日志（用户手上没有 logcat）。 */
    private fun failDirectConnect(message: String, detail: String) {
        videoPath.release()
        busy = false
        // 失败也记一条：用户回来找「上次连的是谁、为什么没成」时，只有成功记录是不够的。
        if (sessionEndpoint.isNotBlank()) {
            rememberConnection(
                sessionEndpoint,
                ConnectionHistory.Mode.DIRECT,
                ConnectionHistory.Result.FAILED,
            )
        }
        applyEffects(lifecycle.connectFailed())
        Log.w(TAG, "direct connect failed: $detail")
        // 路径要写在句子里：`connectStage` 是**整页共用**的一个字段，上一次服务器模式的
        // 「连接信令服务器」会留在这儿 —— 直连失败却报信令，用户会去查一台根本没参与的服务器。
        connectStatus.text = ConnectProgress.failureStatus(connectStage, direct = true)
        connectStatus.visibility = View.VISIBLE
        note("直连失败详情：$detail")
        showError(message)
        renderState()
    }

    /** 「清除直连身份」：下一次连接重新走首次确认（不是静默重新信任）。 */
    private fun clearDirectIdentities() {
        val count = directPins.size()
        directPins.clear()
        Toast.makeText(
            this,
            if (count == 0) "本来就没有记住任何直连身份" else "已清除 $count 台被控端的直连身份",
            Toast.LENGTH_SHORT,
        ).show()
    }

    /**
     * 连接入口：先把「一个输入框」解析成（服务器, 配对码），再走既有链路。
     *
     * 解析交给 [ConnectCode]（纯 Kotlin，三种形式 × 规范化都有单测钉住），这里只做三件事：
     *   1) 串里带了服务器就记进服务器列表（方案 §2「并把它记进服务器列表」）；
     *   2) 服务器从哪来只剩两处：串里，或**列表里选中的那一台**——没有第三个输入框能改它；
     *   3) 缺服务器/缺码/缺 pin 时给一句能照着做的提示，而不是让人去猜该填哪个框。
     */
    /**
     * 自动重连（会话断开后的自愈入口）：连着过、且不是用户主动断开的，就按上次的参数重试。
     *
     * 两条触发路共用这一个入口与同一条退避链（1s → 2s → 4s，成功连上时归零）：
     *  1. 回前台（[onStart]）—— 切后台期间 socket 被系统掐断的场景（2026-12-16 用户报）；
     *  2. 网络恢复（[networkReconnectCallback]）—— Wi-Fi 在**前台期间**断/恢复的场景
     *     （STAB-03：旧实现只有第 1 条，网好了画面也不回来，只能手动重连）。
     *
     * [reason] 只进日志/界面留痕，便于验收时分辨这一试是哪条路触发的。
     */
    private fun maybeAutoReconnect(reason: String) {
        if (!hadSession) return
        if (userClosedSession) return
        if (connected || busy) return
        if (autoReconnectAttempt >= AUTO_RECONNECT_MAX) return
        // 同一波触发只排一次：注册网络监听时系统会对已在线的网络立刻补发一次 onAvailable，
        // 与 onStart 的显式重连撞在同一个瞬间 —— 不去重会把 3 次预算两次烧在同一家。
        val now = SystemClock.elapsedRealtime()
        if (now - lastReconnectScheduleAtMs < RECONNECT_DEDUP_MS) return
        lastReconnectScheduleAtMs = now
        autoReconnectAttempt += 1
        val delayMs = 1000L shl (autoReconnectAttempt - 1) // 1s → 2s → 4s
        note("$reason：会话已断，自动重连（第 $autoReconnectAttempt/$AUTO_RECONNECT_MAX 次）")
        main.postDelayed({
            // 四个条件缺一不可（连接态/忙/有过会话/非用户主动关），拆开反而各成一坨布尔。
            @Suppress("ComplexCondition")
            if (!connected && !busy && hadSession && !userClosedSession) {
                attemptConnect(simulated = false)
            }
        }, delayMs)
    }

    private var lastReconnectScheduleAtMs = -RECONNECT_DEDUP_MS

    /**
     * 网络恢复监听（STAB-03 的触发器 2）：网络重新可用时，若会话断着且非用户主动关，
     * 走 [maybeAutoReconnect] 补试。注册/注销与前台生命周期绑定（[onStart]/[onStop]），
     * 后台期间的网络恢复交给回前台那条路。onAvailable 的到达线程不作承诺，一律 post 回主线程。
     */
    private val networkReconnectCallback = object : ConnectivityManager.NetworkCallback() {
        override fun onAvailable(network: Network) {
            main.post { maybeAutoReconnect("网络恢复") }
        }
    }

    private var networkReconnectWatchRegistered = false

    private fun registerNetworkReconnectWatch() {
        if (networkReconnectWatchRegistered) return
        val cm = getSystemService(ConnectivityManager::class.java) ?: return
        try {
            cm.registerNetworkCallback(
                NetworkRequest.Builder()
                    .addCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)
                    .build(),
                networkReconnectCallback,
            )
            networkReconnectWatchRegistered = true
        } catch (e: Exception) {
            // 注册失败不拦前台：自动重连还有「回前台」那条路，监听只是多一层保险。
            note("网络恢复监听注册失败：${e.message}")
        }
    }

    private fun unregisterNetworkReconnectWatch() {
        if (!networkReconnectWatchRegistered) return
        networkReconnectWatchRegistered = false
        try {
            getSystemService(ConnectivityManager::class.java)
                ?.unregisterNetworkCallback(networkReconnectCallback)
        } catch (_: Exception) {
            // 注销失败唯一可能来自"本就没注册成功"，无需处理。
        }
    }

    private fun attemptConnect(simulated: Boolean) {
        if (busy || connected) return
        // 端点来源与本次身份先落进日志：原来在「详情」卡里，卡删了但它回答的问题是真实存在的
        // （「到底连的是哪台、身份从哪来」），只是不该再占一张卡。
        if (endpointSummary.isNotEmpty()) note("端点：$endpointSummary")
        // 两条路在这一行分岔，之后**没有任何共用部分**：直连那条不解析 `码@服务器`、
        // 不查服务器列表、也不建信令连接（NYCD-163）。intent 的 auto_connect 同样走这里，
        // 于是自动化入口也无法绕开这条分岔。
        if (selectedMode == ConnectScreen.Mode.DIRECT) {
            attemptDirectConnect(simulated)
            return
        }
        val parsed = try {
            ConnectCode.parse(connectStringInput.text.toString())
        } catch (e: ConnectCode.FormatException) {
            showError(e.message ?: "连接串格式不对")
            return
        }
        if (parsed.carriesServer) {
            // 「码@主机:端口」在被控端直连页是正确写法，在这一页却是另一件事：
            // 主机:端口会被当成**信令服务器**。2026-12-09 实测撞到过 —— 用户按提示把直连
            // 地址贴进来，报的是「信令连接被服务端关闭」，而两台机器都不在一个语义里。
            // 直连串只属于直连页：这里不猜、不自动改写，说清并停下。
            showError(
                "「码@主机:端口」是直连写法，这一页不认：这里的主机:端口会被当成信令服务器。" +
                    "要直连被控端请到「直连」页；要用服务器模式，这一页只填配对码。",
            )
            return
        }
        // 服务器只有一个来源：上面选中的那一台。带服务器的串在上一段已经被挡下来了 ——
        // 两个来源（下拉与串）写同一件事时，界面显示的与实际连的必然会对不上（NYCD-186 的老账）。
        val server = currentServer()
        if (server == null) {
            showError(NO_SERVER_HINT)
            return
        }
        // 没有 pin 不再等于「不让连」：这一批改成**首次连接确认**（连上去取指纹 → 弹一次确认 →
        // 确认后落盘）。没有确认就中止握手，绝不静默信任；见 buildTrust 的 Tofu 分支。
        // `parse` 在输入为空或缺码时直接抛 FormatException，所以这里拿到的码一定是规范化过的。
        val code = parsed.code
        if (code == null) {
            showError("请输入配对码：${ConnectCode.expectedForm()}")
            return
        }
        // 记下本次尝试用的码：只有在会话真正建立（enterRealSession）后才落盘为
        // 「上次成功的配对码」（CON-05）——失败连接的码绝不能记。
        lastAttemptedPairCode = code
        if (!ConnectCode.isValid(code)) {
            showError("配对码格式不对（${ConnectCode.display(code)}）：${ConnectCode.expectedForm()}")
            return
        }

        if (simulated) {
            // 模拟预览也要有地址可显示：没有配置就明确报错，绝不静默用一个内置局域网地址顶替。
            enterSimulatedSession(server.host, server.port)
            return
        }

        val trustPlan = try {
            buildTrust(server)
        } catch (e: IllegalArgumentException) {
            showError("TLS pin 格式不对：${e.message}")
            return
        }
        // 会话通道的身份在**发起连接前**就判一次：否则用户要等信令握手、注册、查配对码全部
        // 走完，才在最后一步看到「缺少会话 pin」——那时配对码已经被消费掉了，重连要重新要码。
        // 但这一次判定必须带上 lookupPending：会话身份本来就只能由宿主注册时上报、在 lookup_reply
        // 里回传，预检时它必然还没有。把它当「缺身份」拒绝，等于把「用户只输配对码」这条正常路径
        // 变成永远走不通。真正的拒绝发生在 connectSessionChannel（那时 lookup 已经回来了）。
        sessionPinsForConnect = configuredSessionPins(server.addr)
        // 预检也要带上配对码：用户只输码、没有 pin 时，这条连接的身份就是那个码
        // （TLS + SRP），不是"缺身份"。不传它，正常路径在这里就被判成 Refused。
        val sessionDecision = SessionTransport.decide(
            configured = sessionPinsForConnect,
            typed = sessionPinInput.text.toString(),
            allowPlaintext = DevTrust.allowPlaintext(),
            lookupPending = true,
            pairingCode = ControllerAuth.srpCode(code, srpCode),
        )
        if (sessionDecision.mode == SessionTransport.Mode.Refused) {
            showError(sessionDecision.error ?: "会话通道没有可信身份")
            return
        }
        persistSessionPin(server.addr)
        startRealConnect(server.host, server.port, code, trustPlan)
    }

    // ---------- 服务器列表 ----------

    /**
     * 读服务器列表。旧数据（只有 host/port）在这里补上名称/pin/时间的空位并**写回一次**：
     * 迁移时间必须落盘，否则每次启动都拿到一个新的「迁移时间」，列表顺序会随启动漂移。
     */
    private fun loadServerBook() {
        val raw = getSharedPreferences(PREFS_NAME, MODE_PRIVATE).getString(KEY_SERVER_BOOK, null)
        serverBook = try {
            ServerBook.decode(raw, System.currentTimeMillis())
        } catch (e: Exception) {
            // 坏记录当「没保存过」处理，但**要留痕**：读不出来与从来没有记录是两件事，
            // 后者会让下次连接重新走首次信任，而第一条错误一旦只在界面上一闪就没人知道。
            Log.w(TAG, "server_book unreadable: ${e.message}")
            ServerBook.Book(emptyList(), null)
        }
        if (raw != null && ServerBook.encode(serverBook) != raw) persistServerBook()
        renderServerRow()
    }

    private fun persistServerBook() {
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
            .putString(KEY_SERVER_BOOK, ServerBook.encode(serverBook))
            .apply()
    }

    /**
     * 当前生效的服务器：保存过的选择优先，其次是端点配置给的那台。
     *
     * 后者是**建议值**而不是写死的默认：它来自随包/运维下发的端点配置，用户一旦选了别的，
     * 保存的选择就盖过它（方案约束「不内置唯一服务器」）。
     */
    private fun currentServer(): ConnectCode.Server? = currentEntry()?.asServer()

    private fun currentEntry(): ServerBook.Entry? =
        serverBook.selectedServer()
            ?: suggestedServer()?.let { ServerBook.Entry(it.host, it.port, pin = identityPin(it.addr)) }

    /**
     * 端点配置给的建议值（没配端点、或这个地址已被用户忽略时为 null）。
     *
     * 「忽略」是这一批补的：建议值**不在服务器列表里**，以前删掉列表里同地址的那台之后它又出现，
     * 用户看到的是「默认服务器删不掉」。忽略状态按地址记，换配置照常出现。
     */
    private fun suggestedServer(): ConnectCode.Server? =
        ServerListModel.visibleSuggestion(
            endpoint?.endpoint?.let { ConnectCode.Server(it.host, it.port) },
            ignoredSuggestedAddr,
        )

    /**
     * 这个地址有没有可信身份（信令这一跳只认它）。
     *
     * 两个来源，都必须是**为这个地址**给出的：列表里那一条自带的 pin，或签名 manifest 为同一个
     * 地址签的那条。这就是旧实现最贵的那个坑的反面——拿配置里**任意一台**的 pin 去校验你实际
     * 要连的那台，报出来的却是 `TLS_PIN_MISMATCH`（现场 NYCD-143）。
     *
     * **不读 endpoint.json 的 `pins`**：那份文件没有签名，身份只能来自列表（用户显式给出）
     * 或验签通过的 manifest（`docs/pin-manifest.md` 的口径），否则「下发一个地址」就顺带
     * 「下发了一个身份」。
     */
    private fun identityPin(addr: String): String? =
        serverBook.entry(addr)?.pin ?: trust?.pinsFor(addr)?.firstOrNull()

    /**
     * 内置配置为这个**地址**给出的身份（签名 manifest）。
     *
     * 与 [identityPin] 的差别：这里**不看**列表里那一条。新建/改地址时判断「能不能自动带上 pin」
     * 只能问配置层 —— 列表里那条属于旧地址，带过来就是 NYCD-143 那个坑。
     */
    private fun configPinFor(addr: String): String? = trust?.pinsFor(addr)?.firstOrNull()

    /**
     * 首次连接的确认（在 TLS 握手线程上调用，所以要阻塞等主线程的答案）。
     *
     * 确认之后**当场**在主线程把 pin 写进列表（表里没有就新增一条）并记进 TOFU ——
     * 先落盘再放行，否则「确认了但没记住」会让下一次又弹一遍。
     * 用户取消/超时 → 不落盘，握手被中止（[ServerPinPolicy.firstUse] 抛 [FirstUseDeclinedException]），
     * 条目仍是未确认身份。
     */
    private fun askFirstUseConfirmation(server: ConnectCode.Server, pin: String): Boolean {
        if (isFinishing || isDestroyed) return false
        val answered = CountDownLatch(1)
        val accepted = AtomicBoolean(false)
        runOnUiThread {
            if (isFinishing || isDestroyed) {
                answered.countDown()
                return@runOnUiThread
            }
            AlertDialog.Builder(this)
                .setTitle(ServerPinPolicy.FIRST_USE_TITLE)
                .setMessage(ServerPinPolicy.firstUseMessage(server.addr, pin))
                .setPositiveButton("确认并记住") { _, _ ->
                    rememberConfirmedIdentity(server, pin)
                    accepted.set(true)
                    answered.countDown()
                }
                .setNegativeButton("取消") { _, _ -> answered.countDown() }
                .setOnCancelListener { answered.countDown() }
                .show()
        }
        // 用户可能锁屏走开：等太久就当取消 —— 握手线程不能永远挂着。
        answered.await(2, TimeUnit.MINUTES)
        return accepted.get()
    }

    /** 确认过的身份写进列表那一条（没有就先加一条）+ TOFU。必须在主线程调用。 */
    private fun rememberConfirmedIdentity(server: ConnectCode.Server, pin: String) {
        recordTofu(server.addr, pin)
        selectServer(
            ServerBook.withConfirmedPin(serverBook, server, pin, System.currentTimeMillis()),
            persist = true,
        )
        showServerNotice("已确认并记住身份：${server.addr}")
        note("identity.confirmed addr=${server.addr}")
    }

    /**
     * 主控页「信令服务器」下拉：一项一台，缺 pin 的可见但不可选。
     *
     * 判据全在 [ServerListModel.dropdown]；这里只把结论摆出来。被控端页那一行读的也是同一份
     * 结论（列表与说法只有一份，换页面不该换一套话）。
     */
    private fun renderServerRow() {
        val model = ServerListModel.dropdown(serverBook, suggestedServer(), ::identityPin)
        serverDropdownModel = model
        if (::serverDropdown.isInitialized) {
            serverDropdown.render(
                items = model.options.map { DropdownPicker.Item(it.label, !it.placeholder) },
                selectedIndex = model.selectedIndex,
                hint = model.hint,
                editEnabled = model.buttons.editEnabled,
                deleteEnabled = model.buttons.deleteEnabled,
            )
        }
        if (::controlledServerDropdown.isInitialized) {
            controlledServerDropdown.render(
                items = model.options.map { DropdownPicker.Item(it.label, !it.placeholder) },
                selectedIndex = model.selectedIndex,
                hint = model.hint,
                editEnabled = model.buttons.editEnabled,
                deleteEnabled = model.buttons.deleteEnabled,
            )
        }
        refreshSettings()
    }

    /**
     * 下拉里选了一项。
     *
     * 三种结论：说明行什么也不做；缺 pin 的项给那句拒绝并**把选择器拨回当前项**（重新渲染）；
     * 还没保存的建议值被选中 = 保存它（否则「用了建议值却没记下来」，下次又得从头找）。
     */
    private fun pickServer(index: Int) {
        val model = serverDropdownModel ?: return
        val option = model.options.getOrNull(index) ?: return
        when {
            option.placeholder -> renderServerRow()
            option.suggested -> saveSuggestedServer()
            // 未确认身份的也能选：连接那一步会先弹一次确认（确认前不建会话）。
            else -> selectServer(ServerBook.select(serverBook, option.addr), persist = true)
        }
    }

    /** 选中之后的界面收尾：下拉、被控端那一行都跟着刷。 */
    private fun selectServer(book: ServerBook.Book, persist: Boolean) {
        serverBook = book
        if (persist) persistServerBook()
        renderServerRow()
        // 被控端正在监听时换了服务器：注册对象要跟着换（syncHostRegistration 在 renderControlled 里）。
        if (::controlledStartButton.isInitialized) renderControlled()
    }

    /** 一行带颜色的反馈；失败仍然走 [showError]，这里只报「存下来了」。 */
    private fun showServerNotice(message: String) {
        if (!::serverNotice.isInitialized) return
        serverNotice.text = message
        serverNotice.visibility = View.VISIBLE
    }

    private fun saveSuggestedServer() {
        val suggested = suggestedServer() ?: return
        selectServer(
            ServerBook.upsert(
                serverBook,
                ServerBook.Entry(suggested.host, suggested.port, pin = identityPin(suggested.addr)),
                System.currentTimeMillis(),
            ),
            persist = true,
        )
        showServerNotice("已保存：${suggested.addr}")
        note("已保存服务器 ${suggested.addr}")
    }

    /**
     * 删除一台：**先问一句**。删掉的是一台服务器的地址与身份，而这一行本身不解释后果；
     * 「已连接的会话不受影响」这句必须写出来，否则用户会以为删了就断线。
     */
    private fun confirmDeleteServer(addr: String) {
        AlertDialog.Builder(this)
            .setTitle("删除 $addr？")
            .setMessage("删除后这台不再出现在列表里，已连接的会话不受影响。")
            .setPositiveButton("删除") { _, _ -> deleteServer(addr) }
            .setNegativeButton("取消", null)
            .show()
    }

    /**
     * 下拉上的「删除」：结论来自 [ServerListModel.Buttons.deleteIsIgnore]。
     * 已保存条目 = 从表里删；未保存的建议值 = 记住忽略它（否则那条永远删不掉）。
     */
    private fun deleteSelectedServer() {
        val model = serverDropdownModel ?: return
        if (model.buttons.deleteIsIgnore) {
            confirmIgnoreSuggested()
            return
        }
        serverBook.selectedServer()?.let { confirmDeleteServer(it.addr) }
    }

    private fun confirmIgnoreSuggested() {
        val suggested = ServerListModel.visibleSuggestion(
            endpoint?.endpoint?.let { ConnectCode.Server(it.host, it.port) },
            ignoredSuggestedAddr,
        ) ?: return
        AlertDialog.Builder(this)
            .setTitle("忽略建议值 ${suggested.addr}？")
            .setMessage(
                "它来自随包或运维下发的端点配置，不在服务器列表里；忽略后不会再出现在下拉里，" +
                    "连接时也不再作为兜底。列表里已保存的服务器不受影响。",
            )
            .setPositiveButton("忽略") { _, _ -> ignoreSuggestedServer(suggested.addr) }
            .setNegativeButton("取消", null)
            .show()
    }

    private fun ignoreSuggestedServer(addr: String) {
        ignoredSuggestedAddr = addr
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
            .putString(KEY_IGNORED_SUGGESTION, addr)
            .apply()
        renderServerRow()
        showServerNotice("已忽略建议值 $addr（它不在服务器列表里）")
        note("忽略建议服务器 $addr")
    }

    /**
     * 用户把被忽略的那个地址**存进列表**了：清掉忽略标记 —— 现在它是一条正常的已保存服务器，
     * 删除走真删除，不需要再靠标记压着。不清的话，删掉这条之后它又会被当成「已忽略」而消失。
     */
    private fun clearIgnoredSuggestedIf(addr: String) {
        if (ignoredSuggestedAddr != null && ignoredSuggestedAddr.equals(addr, ignoreCase = true)) {
            ignoredSuggestedAddr = null
            getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
                .remove(KEY_IGNORED_SUGGESTION)
                .apply()
        }
    }

    /**
     * 返回手势（用户 2026-12-08）：一次回上一页，主页上连滑两次才问要不要退出。
     *
     * 以前完全没有返回处理 —— 系统默认行为就是「一次就 finish()」，用户手里是「一不小心就没了」。
     * 这里不引 androidx（模块里一个 androidx 依赖都没有，也不许为这个加）：API 33+ 注册
     * `OnBackInvokedCallback`（预测性返回的现代入口），24..32 只有 `onBackPressed()` 这一条框架 API。
     * 两条都只调 [handleBack]，结论统一由 [BackPolicy] 给 —— 界面里不写第二套 if。
     */
    private fun installBackHandler() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            onBackInvokedDispatcher.registerOnBackInvokedCallback(
                OnBackInvokedDispatcher.PRIORITY_DEFAULT,
            ) { handleBack() }
        }
    }

    /** 距上一次「在主页按返回」的毫秒数；没按过（或已经用掉了）为 null。 */
    private var lastHomeBackAt: Long? = null

    /** 主页 = 主页这一页正在显示（整页日志盖在上面时不算：那时返回应当关日志）。 */
    private fun onHomePage(): Boolean =
        currentPage == AppShell.Page.ROLE && !isLogPageOpen()

    @Suppress("DEPRECATION")
    override fun onBackPressed() {
        handleBack()
    }

    private fun handleBack() {
        // 文件管理页开着：一次返回只关它，会话与页面都不动。
        if (fileManagerView != null) {
            lastHomeBackAt = null
            closeFileManager()
            return
        }
        // 整页日志开着：一次返回只关这一层（回打开它的那一页），不许落到两级退出的判据上。
        // 判据在 [LogBoxActions.backClosesLogPage] —— 页面开着时它恒为 true，单测钉住这条顺序。
        if (LogBoxActions.backClosesLogPage(isLogPageOpen())) {
            lastHomeBackAt = null
            closeLogPage()
            return
        }
        // 会话里两层各自只管一层（COL-267，用户原话是「进入画面与退出画面都可返回处理」）：
        //  * 画面：返回 = 回控制页，会话不断；
        //  * 控制页：返回 = 问要不要断开（它已经是会话的主界面，没有「上一页」可退）。
        if (::sessionPane.isInitialized && sessionPane.visibility == View.VISIBLE) {
            lastHomeBackAt = null
            // 模型不知道这块画面（模拟预览直接进了画面）时，界面自己退：会话并不因此结束。
            if (sessionControl.desktopOn) sessionControl.toggleDesktop(controlLink) else leavePictureUi()
            applyControlUi()
            return
        }
        if (::controlPane.isInitialized && controlPane.visibility == View.VISIBLE) {
            lastHomeBackAt = null
            confirmDisconnect()
            return
        }
        val since = lastHomeBackAt?.let { System.currentTimeMillis() - it }
        when (BackPolicy.decide(onHomePage(), since)) {
            BackPolicy.Action.NavigateBack -> {
                lastHomeBackAt = null
                showPage(AppShell.Page.ROLE)
            }
            BackPolicy.Action.ShowExitConfirm -> {
                lastHomeBackAt = null
                confirmExitApp()
            }
            BackPolicy.Action.Ignore -> lastHomeBackAt = System.currentTimeMillis()
        }
    }

    /** 退出确认：确认按钮用危险色 —— 它会断会话，和「返回」不是一回事。 */
    private fun confirmExitApp() {
        if (isFinishing || isDestroyed) return
        val dialog = AlertDialog.Builder(this)
            .setTitle(BackPolicy.EXIT_TITLE)
            .setMessage(BackPolicy.EXIT_MESSAGE)
            .setPositiveButton(BackPolicy.EXIT_CONFIRM) { _, _ -> finish() }
            .setNegativeButton(BackPolicy.EXIT_CANCEL, null)
            .create()
        dialog.show()
        dialog.getButton(AlertDialog.BUTTON_POSITIVE)?.setTextColor(ui.color(R.color.nyc_danger))
    }

    /**
     * 整页日志是从哪一页打开的：关闭时回到那里，而不是固定回主页（NYCD-196）。
     *
     * 整页日志借走页面区域（不是独立页面，导航里也没有它），所以「从哪来回哪去」只能自己记：
     * 从主控端点「查看全部」再返回，落在主控页 —— 用户才认为日志被关掉了。
     */
    private var logReturnPage = AppShell.Page.ROLE

    private fun isLogPageOpen(): Boolean =
        ::pageLog.isInitialized && pageLog.visibility == View.VISIBLE

    /** 关闭整页日志：页内「返回」控件与系统返回都走这里（判据见 [LogBoxActions.returnPageOnClose]）。 */
    private fun closeLogPage() {
        showPage(LogBoxActions.returnPageOnClose(logReturnPage))
    }

    private fun loadIgnoredSuggestion() {
        ignoredSuggestedAddr = getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
            .getString(KEY_IGNORED_SUGGESTION, null)
            ?.trim()
            ?.takeIf { it.isNotEmpty() }
    }

    private fun deleteServer(addr: String) {
        selectServer(ServerBook.remove(serverBook, addr), persist = true)
        val next = serverBook.selectedServer()?.addr ?: suggestedServer()?.addr
        showServerNotice("已删除 $addr；当前：${next ?: "没有可用的服务器"}")
        note("删除服务器 $addr；当前：${next ?: "没有可用的服务器"}")
    }

    private fun editServer(from: String, next: ServerBook.Entry) {
        clearIgnoredSuggestedIf(next.addr)
        selectServer(ServerBook.edit(serverBook, from, next), persist = true)
        showServerNotice("已保存：${next.addr}")
        note("已保存服务器 ${next.addr}")
    }

    // ---------- 直连目标列表（NYCD-186） ----------

    /** 主控页「直连」下拉：选中即把地址/端口填进下面的连接目标。判据在 [DirectTargetListModel]。 */
    private fun renderDirectTargetRow() {
        val model = DirectTargetListModel.build(directBook)
        directDropdownModel = model
        if (::directDropdown.isInitialized) {
            directDropdown.render(
                items = model.options.map { DropdownPicker.Item(it.label, !it.placeholder) },
                selectedIndex = model.selectedIndex,
                hint = model.hint,
                editEnabled = model.buttons.editEnabled,
                deleteEnabled = model.buttons.deleteEnabled,
            )
        }
    }

    private fun pickDirectTarget(index: Int) {
        val model = directDropdownModel ?: return
        val option = model.options.getOrNull(index) ?: return
        if (option.placeholder || option.addr.isEmpty()) {
            renderDirectTargetRow()
            return
        }
        selectDirectTarget(DirectTargetBook.select(directBook, option.addr), persist = true)
    }

    /** 选中之后：落盘、刷新下拉。选中的那台就是连接目标（没有别的控件要同步）。 */
    private fun selectDirectTarget(book: DirectTargetBook.Book, persist: Boolean) {
        directBook = book
        if (persist) persistDirectBook()
        renderDirectTargetRow()
    }

    /**
     * 读直连目标列表。
     *
     * 第一次升级（prefs 里还没有这个键）时用 `direct_pins` 里记住的地址**迁一次**：以前连过的
     * 那几台应当直接出现在下拉里，而不是让用户重新填一遍。只在那一次（raw == null）做，
     * 删光之后不会再长回来。
     */
    private fun loadDirectBook() {
        val prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
        val raw = prefs.getString(KEY_DIRECT_TARGETS, null)
        directBook = try {
            DirectTargetBook.decode(raw, System.currentTimeMillis())
        } catch (e: Exception) {
            Log.w(TAG, "direct_targets unreadable: ${e.message}")
            DirectTargetBook.Book(emptyList(), null)
        }
        if (raw == null) {
            val seeded = seedDirectTargets()
            if (seeded.targets.isNotEmpty()) {
                directBook = seeded
                persistDirectBook()
                note("已把 ${seeded.targets.size} 台连过的被控端加进直连列表")
            }
        } else if (DirectTargetBook.encode(directBook) != raw) {
            persistDirectBook()
        }
        renderDirectTargetRow()
    }

    private fun seedDirectTargets(): DirectTargetBook.Book {
        var seeded = DirectTargetBook.Book(emptyList(), null)
        for (address in directPins.addresses()) {
            val entry = try {
                DirectTargetBook.fromAddress(address)
            } catch (e: DirectAddress.FormatException) {
                Log.w(TAG, "direct_pins entry skipped: $address")
                continue
            }
            seeded = DirectTargetBook.upsert(seeded, entry)
        }
        // 迁移只负责「让它们出现在下拉里」：不替用户选一台，也不往连接框里填任何东西。
        return seeded.copy(selected = null)
    }

    private fun persistDirectBook() {
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
            .putString(KEY_DIRECT_TARGETS, DirectTargetBook.encode(directBook))
            .apply()
    }

    private fun confirmDeleteDirectTarget(addr: String) {
        AlertDialog.Builder(this)
            .setTitle("删除 $addr？")
            .setMessage("删除后这台不再出现在直连列表里；已记住的身份记录不受影响（「清除直连身份」才清那个）。")
            .setPositiveButton("删除") { _, _ -> deleteDirectTarget(addr) }
            .setNegativeButton("取消", null)
            .show()
    }

    private fun deleteDirectTarget(addr: String) {
        selectDirectTarget(DirectTargetBook.remove(directBook, addr), persist = true)
        note("已从直连列表删除 $addr")
    }

    /** 添加/编辑被控端的三个框 + 一行就地报错（错误就地显示，不关对话框）。 */
    private class DirectTargetForm(
        val body: LinearLayout,
        val name: EditText,
        val host: EditText,
        val port: EditText,
        val error: TextView,
    )

    private fun directTargetForm(existing: DirectTargetBook.Entry?): DirectTargetForm {
        val body = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(20), dp(8), dp(20), 0)
        }
        val name = labeledInput(body, "名称（可选）", "例如：家里 / 办公室 / 客户机房")
        val host = labeledInput(body, "被控端地址", "例如 192.168.1.10（IPv6 写 fe80::1）")
        // 默认端口只作为占位提示：填成文本的话用户会以为「已经填好了」，连出来的是上一台的地址。
        val port = labeledInput(body, "端口", "留空不代表默认；例如 ${loadDefaultPort()}")
        val initial = FormDefaults.directTarget(existing)
        name.setText(initial.name)
        host.setText(initial.host)
        port.setText(initial.port)
        val error = TextView(this).apply {
            textSize = 12f
            setTextColor(ui.color(R.color.nyc_danger))
            visibility = View.GONE
            setPadding(0, 0, 0, dp(8))
        }
        body.addView(error)
        return DirectTargetForm(body, name, host, port, error)
    }

    /**
     * 添加/编辑被控端。保存按钮自己接管：校验失败时对话框必须留着，否则用户得重新敲地址。
     *
     * 校验只走 [DirectTargetBook.fromInput]（端口 1–65535、host 非空与「连接时」同一份实现）。
     */
    private fun showDirectTargetDialog(editAddr: String?) {
        val existing = editAddr?.let { directBook.entry(it) }
        if (editAddr != null && existing == null) return
        val form = directTargetForm(existing)
        val dialog = AlertDialog.Builder(this)
            .setTitle(if (existing == null) "添加被控端" else "编辑被控端")
            .setView(ScrollView(this).apply { addView(form.body) })
            .setPositiveButton("保存", null)
            .setNegativeButton("取消", null)
            .create()
        dialog.show()
        dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
            val entry = try {
                DirectTargetBook.fromInput(
                    form.name.text.toString(),
                    form.host.text.toString(),
                    form.port.text.toString(),
                )
            } catch (e: DirectAddress.FormatException) {
                form.error.text = e.message ?: DirectAddress.expectedForm()
                form.error.visibility = View.VISIBLE
                return@setOnClickListener
            }
            form.error.visibility = View.GONE
            val book = if (existing == null) {
                DirectTargetBook.upsert(directBook, entry, System.currentTimeMillis())
            } else {
                DirectTargetBook.edit(directBook, existing.addr, entry)
            }
            selectDirectTarget(book, persist = true)
            note("已保存被控端 ${entry.addr}")
            dialog.dismiss()
        }
    }

    // ---------- 连接历史（NYCD-186） ----------

    private fun loadConnectionHistory() {
        val raw = getSharedPreferences(PREFS_NAME, MODE_PRIVATE).getString(KEY_CONNECTION_HISTORY, null)
        connectionHistory = try {
            ConnectionHistory.decode(raw)
        } catch (e: Exception) {
            Log.w(TAG, "connection_history unreadable: ${e.message}")
            emptyList()
        }
        renderConnectionHistory()
    }

    private fun persistConnectionHistory() {
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
            .putString(KEY_CONNECTION_HISTORY, ConnectionHistory.encode(connectionHistory))
            .apply()
    }

    /** 连接成功/失败各记一条（直连与信令混在一张表里，靠「方式」分清）。 */
    private fun rememberConnection(target: String, mode: ConnectionHistory.Mode, result: ConnectionHistory.Result) {
        connectionHistory = ConnectionHistory.record(
            connectionHistory, target, mode, result, System.currentTimeMillis(),
        )
        persistConnectionHistory()
        renderConnectionHistory()
    }

    private fun renderConnectionHistory() {
        if (!::connectionHistoryBox.isInitialized) return
        val model = ConnectionHistoryModel.outbound(connectionHistory, System.currentTimeMillis())
        connectionHistoryBox.removeAllViews()
        connectionHistoryEmpty.text = model.emptyText
        connectionHistoryEmpty.visibility = if (model.empty) View.VISIBLE else View.GONE
        connectionClearAction.isEnabled = model.clearEnabled
        connectionClearAction.alpha = if (model.clearEnabled) 1f else 0.45f
        for (row in model.rows) {
            val line = ui.row(row.target, row.subtitle)
            if (row.failed) line.subtitle.setTextColor(ui.color(R.color.nyc_danger))
            connectionHistoryBox.addView(line.row)
        }
    }

    /** 清空要二次确认：它抹掉的是用户找回「上次连的是谁」的唯一线索。 */
    private fun confirmClearConnectionHistory() {
        if (connectionHistory.isEmpty()) return
        AlertDialog.Builder(this)
            .setTitle("清空连接历史？")
            .setMessage("只清这份记录，不影响已保存的服务器、直连目标与会话。")
            .setPositiveButton("清空") { _, _ ->
                connectionHistory = emptyList()
                persistConnectionHistory()
                renderConnectionHistory()
                note("已清空连接历史")
            }
            .setNegativeButton("取消", null)
            .show()
    }

    /**
     * 设置页「设备信息」卡：两行可复制 + 一行身份状态。判据在 [DeviceInfoModel] ——
     * 身份不可用时两行只写原因，不给「复制一句不可用」。
     */
    private fun renderDeviceInfo() {
        if (!::settingsDeviceIdRow.isInitialized) return
        val identity = deviceIdentity
        val model = DeviceInfoModel.build(
            deviceId = identity?.deviceId,
            fingerprint = identity?.fingerprintHex,
            reason = if (identity == null) deviceIdentityReason else null,
            hardwareBacked = identity?.hardwareBacked,
        )
        fun bind(row: Ui.RowView, id: String) {
            val field = model.fields.first { it.id == id }
            row.title.text = field.value
            row.subtitle.text = field.note
            row.row.isClickable = field.copyable
            row.row.isFocusable = field.copyable
            row.row.contentDescription =
                if (field.copyable) field.label + "，点击复制" else field.label + "：" + field.value
            row.row.setOnClickListener {
                if (field.copyable) {
                    DeviceInfoModel.copy(field) { label, value -> copyText(label, value) }
                }
            }
        }
        bind(settingsDeviceIdRow, "device_info_id")
        bind(settingsFingerprintRow, "device_info_fingerprint")
        val status = model.fields.first { it.id == "device_info_identity" }
        settingsIdentityStatus.text = status.label + "：" + status.value + " · " + status.note
    }

    /**
     * 设置 → 通用 → 媒体支持的一行：标题 + 说明 + 一个开关。
     *
     * 开关写进同一份 prefs（[MediaConsent.KEY_CAMERA] / [KEY_MICROPHONE]），改完立刻刷新
     * 两处显示；真正的生效时机是「下一次被控连接」，说明里写着。
     */
    private fun mediaSwitchRow(id: String, key: String): Pair<View, Switch> {
        val item = requireNotNull(SettingsCatalog.item(id)) { "设置项未登记：$id" }
        val row = ui.row(item.title, item.note)
        val toggle = Switch(this).apply {
            isChecked = getSharedPreferences(PREFS_NAME, MODE_PRIVATE).getBoolean(key, MediaConsent.default())
            contentDescription = item.title
            setOnCheckedChangeListener { _, checked ->
                getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit().putBoolean(key, checked).apply()
                note((if (checked) "已允许" else "已拒绝") + "：" + item.title)
                renderMediaConsent()
            }
        }
        row.row.addView(toggle)
        return row.row to toggle
    }

    /**
     * 设置 → 通用 → 远程解锁服务的一行：「记住锁屏密码（加密）」开关。
     *
     * 默认开启（用户 2026-12-12 的口径：输入一次，以后点解锁就直接解锁）。关掉时
     * **立刻**清掉已记住的密文与 Keystore 密钥；只是把开关置灰不算关闭。
     */
    private fun unlockRememberRow(): Pair<View, Switch> {
        val item = requireNotNull(SettingsCatalog.item(SettingsCatalog.GENERAL_UNLOCK_REMEMBER)) {
            "设置项未登记：${SettingsCatalog.GENERAL_UNLOCK_REMEMBER}"
        }
        val row = ui.row(item.title, item.note)
        val toggle = Switch(this).apply {
            isChecked = getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
                .getBoolean(UnlockSecretSettings.KEY, UnlockSecretSettings.default())
            contentDescription = item.title
            setOnCheckedChangeListener { _, checked ->
                getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
                    .putBoolean(UnlockSecretSettings.KEY, checked).apply()
                if (!checked) {
                    unlockSecrets.clear()
                    note("已关闭记住密码并清除已保存的密文")
                } else {
                    note("已开启记住密码：下次解锁成功后保存")
                }
                row.subtitle.text = UnlockSecretSettings.stateText(checked)
            }
        }
        row.row.addView(toggle)
        return row.row to toggle
    }

    /**
     * 把同一份值写到两处：设置里的两个开关、被控端页那块只读状态。
     *
     * 判据（「已允许 / 未允许」与关闭时的口径）在 [MediaConsent]；这里只落字。
     */
    private fun renderMediaConsent() {
        val prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
        val camera = prefs.getBoolean(MediaConsent.KEY_CAMERA, MediaConsent.default())
        val mic = prefs.getBoolean(MediaConsent.KEY_MICROPHONE, MediaConsent.default())
        if (::settingsMediaCameraSwitch.isInitialized) settingsMediaCameraSwitch.isChecked = camera
        if (::settingsMediaMicSwitch.isInitialized) settingsMediaMicSwitch.isChecked = mic
        val rows = MediaConsent.readonlyRows(camera, mic)
        if (::controlledMediaCameraRow.isInitialized) {
            controlledMediaCameraRow.title.text = rows[0].first
            controlledMediaCameraRow.subtitle.text = rows[0].second
            controlledMediaMicRow.title.text = rows[1].first
            controlledMediaMicRow.subtitle.text = rows[1].second
        }
    }

    /**
     * 添加/编辑对话框：名称 + 地址（pin 不再摆在必经路径上）+ 一行就地报错。
     *
     * [advanced] 是「高级：手动指定服务端指纹」的开关，[pinBox] 是折叠起来的那个输入框
     * （标签与输入框一起藏，藏一个会在表单里留一个孤立标签）。
     */
    private class ServerForm(
        val body: LinearLayout,
        val name: EditText,
        val addr: EditText,
        val advanced: CheckBox,
        val pinBox: LinearLayout,
        val pin: EditText,
        val error: TextView,
    )

    private fun serverForm(existing: ServerBook.Entry?): ServerForm {
        val body = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(20), dp(8), dp(20), 0)
        }
        // 整条连接串也收：用户往往是把宿主打印的串整段贴进来。
        val name = labeledInput(body, "名称（可选）", "例如：生产 / 客户机房")
        val addr = labeledInput(body, "地址 host:端口", "例如 100.27.204.28:8443")
        // 新建 = 空串；编辑 = 那一条自己的值。**不许**回落到当前服务器：
        // 预填当前地址会让每次「添加」都按地址合并到同一条上（.217 上的「只显示一条 / 添加会覆盖」）。
        val initial = FormDefaults.server(existing)
        name.setText(initial.name)
        addr.setText(initial.addr)

        // pin 不在必经路径上：默认由「已保存 / 内置配置 / 首次连接确认」自动给。
        // 折叠的入口只给高安全场景（自己核过指纹、要显式钉住）。
        val advanced = CheckBox(this).apply {
            text = ServerPinPolicy.ADVANCED_LABEL
            setTextSize(TypedValue.COMPLEX_UNIT_PX, resources.getDimension(R.dimen.nyc_text_small))
            setTextColor(ui.color(R.color.nyc_text_muted))
            isChecked = false
        }
        body.addView(advanced)
        val pinBox = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        val pin = labeledInput(pinBox, "服务端 pin（64 位十六进制）", "留空 = 未确认身份；下次连接会弹一次确认")
        pin.setText(initial.pin)
        pinBox.visibility = View.GONE
        body.addView(pinBox)
        advanced.setOnCheckedChangeListener { _, checked ->
            pinBox.visibility = if (checked) View.VISIBLE else View.GONE
        }
        val error = TextView(this).apply {
            textSize = 12f
            setTextColor(ui.color(R.color.nyc_danger))
            visibility = View.GONE
            setPadding(0, 0, 0, dp(8))
        }
        body.addView(error)
        if (existing != null) {
            // 身份从哪来要看得出：这条记录自带的 pin、内置配置给的、还是两者都没有（下次连接再确认）。
            val decision = ServerPinPolicy.decide(existing.pin, configPinFor(existing.addr))
            body.addView(TextView(this).apply {
                text = if (decision.identityKnown) {
                    "身份状态：已固定服务端身份（来源：${decision.source.label}）"
                } else {
                    "身份状态：${ServerPinPolicy.UNCONFIRMED_TEXT}（下次连接会弹一次确认）"
                }
                textSize = 12f
                setTextColor(ui.color(R.color.nyc_text_muted))
                setPadding(0, 0, 0, dp(8))
            })
        }
        return ServerForm(body, name, addr, advanced, pinBox, pin, error)
    }

    /**
     * 添加/编辑：三个字段就地校验，错误写在字段下面。
     *
     * 为什么按钮要自己接管（而不是用 `setPositiveButton` 的默认行为）：默认一点就关，
     * 用户得重新打开对话框、重敲 64 位 hex。格式错时对话框必须留着。
     */
    private fun showServerFormDialog(editAddr: String?) {
        val existing = editAddr?.let { serverBook.entry(it) }
        if (editAddr != null && existing == null) return
        val form = serverForm(existing)
        val dialog = AlertDialog.Builder(this)
            .setTitle(if (existing == null) "添加服务器" else "编辑服务器")
            .setView(ScrollView(this).apply { addView(form.body) })
            .setPositiveButton("保存", null)
            .setNegativeButton("取消", null)
            .create()
        dialog.show()
        dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
            val entry = readServerForm(form, existing)
            if (entry == null) return@setOnClickListener
            if (existing == null) {
                selectServer(
                    ServerBook.upsert(serverBook, entry, System.currentTimeMillis()),
                    persist = true,
                )
                clearIgnoredSuggestedIf(entry.addr)
                showServerNotice("已加入服务器列表：${entry.addr}")
            } else {
                editServer(existing.addr, entry)
            }
            dialog.dismiss()
        }
    }

    /**
     * 表单 → 一条记录；不合格时把原因写在表单里并返回 null。
     *
     * pin 的决定在 [ServerPinPolicy.pinOnSave]：高级收起时**不读**那个输入框（它可能是空字符串，
     * 而空字符串会被误解成「清掉身份」）；地址没变就保留原 pin，地址变了取新地址的内置配置。
     */
    private fun readServerForm(form: ServerForm, existing: ServerBook.Entry?): ServerBook.Entry? {
        val server = try {
            ConnectCode.parseServerText(form.addr.text.toString())
        } catch (e: ConnectCode.FormatException) {
            return formError(form, e.message ?: "服务器地址格式不对")
        }
        val advancedPin = if (form.advanced.isChecked) {
            try {
                PinHex.normalize(form.pin.text.toString())
            } catch (e: IllegalArgumentException) {
                return formError(form, e.message ?: "服务端 pin 必须是 64 位十六进制")
            }
        } else {
            null
        }
        val pin = ServerPinPolicy.pinOnSave(
            existingAddr = existing?.addr,
            existingPin = existing?.pin,
            typedAddr = server.addr,
            advancedOpen = form.advanced.isChecked,
            advancedPin = advancedPin,
            configPin = configPinFor(server.addr),
        )
        form.error.visibility = View.GONE
        return ServerBook.Entry(
            host = server.host,
            port = server.port,
            name = form.name.text.toString().trim().takeIf { it.isNotEmpty() },
            pin = pin,
        )
    }

    private fun formError(form: ServerForm, message: String): ServerBook.Entry? {
        form.error.text = message
        form.error.visibility = View.VISIBLE
        return null
    }

    // ---------- 服务器身份（TOFU） ----------

    /** TOFU 记录读盘。读不出来时**必须留痕**：记录没了等于下次连接重新首次信任。 */
    private fun loadTofu() {
        val prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
        val storedValue = prefs.all[KEY_TOFU]
        tofuStoreCorrupted = false
        tofu = try {
            // getString 本身也可能因 SharedPreferences 类型不符而抛 ClassCastException，
            // 因此必须放在 try 内，不能只保护 JSON decode。
            TofuStore.decode(prefs.getString(KEY_TOFU, null))
        } catch (e: Exception) {
            // 原始内容先备份，绝不把损坏的既有信任库降级成 FIRST_USE。
            tofuStoreCorrupted = true
            val backup = when (storedValue) {
                null -> null
                is String -> storedValue
                else -> "type=${storedValue.javaClass.name}; value=$storedValue"
            }
            if (backup != null) {
                val saved = prefs.edit().putString(KEY_TOFU_CORRUPT_BACKUP, backup).commit()
                if (!saved) Log.e(TAG, "tofu corruption backup could not be persisted")
            }
            Log.e(TAG, "tofu unreadable; trust disabled until explicit reset: ${e.message}")
            emptyMap()
        }
    }

    private fun persistTofu() {
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
            .putString(KEY_TOFU, TofuStore.encode(tofu))
            .apply()
    }

    /**
     * 记下这台服务器的身份。
     *
     * 一致时什么都不动（TOFU 的锚点是**第一次**见到的时刻）；不一致时覆盖并把时间戳记为现在 ——
     * 那是用户点「继续」之后的一条新记录，沿用旧时间会让「什么时候变的」无从回答。
     */
    private fun recordTofu(addr: String, pin: String) {
        val existing = tofu[addr]
        // 验过的身份同时写回列表那一条：列表里的 pin 从此是**真的验过**的值，下次连它就是严格校验。
        // 不写回去的话，第一次信任建立的身份只活在 TOFU 表里，而列表会一直说「缺 pin，不能使用」。
        runOnUiThread {
            val book = ServerBook.withPin(serverBook, addr, pin)
            if (book != serverBook) {
                selectServer(book, persist = true)
            }
        }
        if (existing != null && TlsPin.samePin(existing.pin, pin)) return
        tofu = tofu + (addr to TofuStore.Record(pin, System.currentTimeMillis()))
        persistTofu()
        // 只记「换过没有」与时刻，不记指纹本身：日志会进控制台与用户可提交的 issue 附件，
        // 而身份指纹是安全材料（`secret` 门禁对 pin 进日志是零容忍）。
        Log.i(TAG, "tofu.record addr=$addr replaced=${existing != null} first_seen=${tofu[addr]?.firstSeenMs}")
    }

    /**
     * 这一跳信不信、凭什么信（方案 §P0）。判定在 [ServerIdentity]，这里只搬值并记一行日志。
     *
     * 身份值只有两个来源（见 [identityPin]）：列表里那一条的 pin，或签名 manifest 为**这个地址**
     * 签的那条。旧实现还有第三个来源——「高级」里一个不分地址的输入框，于是把一台机器的 pin
     * 用到了另一台上（NYCD-143）；那个框已经删掉，归属判断因此不需要再存在。
     *
     * 日志每次连接都打：事后排查「这次凭什么信了这台」时，只有这一行能回答当时走的是哪条分支。
     */
    private fun buildTrust(server: ConnectCode.Server): SignalingTrust {
        if (tofuStoreCorrupted) {
            throw IllegalStateException("TOFU_STORE_CORRUPTED: 信任记录已损坏。为避免静默重新信任，请先在设置中明确清除并重置服务器身份记录。")
        }
        val addr = server.addr
        // 只把**列表里那一条**的 pin 传进去：manifest 的来源标签由 ServerIdentity 自己按地址挑，
        // 两者的区别要留在日志里（「这条是谁给的」是出事时唯一能查的东西）。
        val pinned = serverBook.entry(addr)?.pin
        val decision = ServerIdentity.decide(
            targetAddr = addr,
            typedPin = pinned,
            trusted = trust?.identities().orEmpty(),
            knownTofuPin = tofu[addr]?.pin,
        )
        Log.i(TAG, "identity " + ServerIdentity.describe(addr, decision) + " pinned=${pinned != null}")
        lastIdentity = decision
        lastIdentityAddr = addr
        return when (decision) {
            is ServerIdentity.Decision.Pinned -> SignalingTrust.Pinned(decision.pins)
            is ServerIdentity.Decision.Tofu -> SignalingTrust.Tofu(addr, decision.knownPin) { learned ->
                if (decision.knownPin == null) {
                    // 这个地址从没见过：弹一次确认。落盘与中止都由 firstUse 一处决定
                    // （确认才写身份并放行；取消/超时抛 FirstUseDeclinedException，握手到此为止）。
                    ServerPinPolicy.firstUse(
                        confirmed = askFirstUseConfirmation(server, learned),
                        remember = { rememberConfirmedIdentity(server, learned) },
                    )
                } else {
                    // 有 TOFU 记录（老版本留下的）：不再打扰用户，但要把身份补写进列表那一条，
                    // 否则列表永远显示「未确认」而连接又走得通 —— 两处说法对不上。
                    runOnUiThread { rememberConfirmedIdentity(server, learned) }
                }
            }
        }
    }

    /**
     * TOFU：服务器身份变了。**提示 + 一键继续**，不阻断（方案 §P0）。
     *
     * 只显示新旧指纹的前 8 位：全 64 位在手机上读不完，而 8 位足够回答「是不是我自己换的证书」。
     * 真正要对账时完整值在日志里（`tls.identity_changed` 那行）。
     */
    private fun promptIdentityChange(e: TlsIdentityChangedException, onContinue: () -> Unit) {
        if (isFinishing || isDestroyed) return
        AlertDialog.Builder(this)
            .setTitle("服务器身份变了")
            .setMessage(
                "${e.addr} 这次出示的身份与上次记下的不一样：\n\n" +
                    "上次：${TofuStore.prefix(e.knownPin)}\n" +
                    "这次：${TofuStore.prefix(e.presentedPin)}\n\n" +
                    "如果是你换了证书（重装 / 续期 / 换机器），点「继续」即可，本机会记住这次的身份。" +
                    "如果没有换过，先弄明白这台服务器发生了什么再继续。",
            )
            .setPositiveButton("继续") { _, _ -> onContinue() }
            .setNegativeButton("取消", null)
            .show()
    }

    /**
     * 把「现在在哪一级」写成界面上的一行，并记住失败时停在的那一级。
     *
     * 后台线程调用：只有控件更新走 UI 线程。`busy` 已经落回 false（成功/失败）时不再写，
     * 否则成功进会话之后还会闪一行「正在…」。
     */
    private fun setConnectStage(stage: ConnectStage, target: String? = null) {
        connectStage = stage
        val line = ConnectProgress.progress(stage, target)
        note("连接阶段：" + line)
        runOnUiThread {
            if (!::connectStatus.isInitialized || !busy) return@runOnUiThread
            connectStatus.text = line
            connectStatus.visibility = View.VISIBLE
        }
    }

    /**
     * 选路过程中的一行事实（"同时在准备中继"/"直连不通（原因）→ 已切中继"）。
     *
     * 与 [setConnectStage] 同一个守卫：成功或失败之后（`busy` 已落回 false）不再写，
     * 否则会话页会闪一行过期的"正在…"。
     */
    private fun setConnectNote(line: String) {
        runOnUiThread {
            if (!::connectStatus.isInitialized || !busy) return@runOnUiThread
            connectStatus.text = line
            connectStatus.visibility = View.VISIBLE
        }
    }

    /** 后台线程跑真实握手；任何失败都回到 UI 线程如实报错。 */
    private fun startRealConnect(host: String, port: Int, code: String, trustPlan: SignalingTrust) {
        val attemptIndex = realConnectAttempts++
        busy = true
        note("开始连接 " + host + ":" + port + "（第 " + (attemptIndex + 1) + " 次）")
        errorText.visibility = View.GONE
        connectStage = ConnectStage.PREPARE
        connectStatus.text = ConnectProgress.progress(ConnectStage.PREPARE, null)
        connectStatus.visibility = View.VISIBLE
        renderState()

        // 保活服务从「开始握手」就起，而不是等会话建立：Android 12+ 从后台启动前台服务会被
        // 直接拒绝（ForegroundServiceStartNotAllowedException），而握手期间用户随时可能切走。
        // 先起服务，握手本身也不会因为进程被冻结而卡死。
        sessionEndpoint = "$host:$port"
        connectWentBackground = false
        applyEffects(lifecycle.beginConnect())
        requestNotificationPermission()

        Thread {
            var sig: SignalingClient? = null
            var sess: SessionClient? = null
            // 失败发生在哪一跳：同样一条 TLS_PIN_MISMATCH，信令那份 pin 来自运维下发的
            // manifest（用户清不清都一样），会话那份是**这台被控端**的证书（换机器就会变，
            // 清掉让它重发才是正确动作）。不分开就只会给出一句谁都用不上的统一提示。
            var phase = "信令"
            // 失败时给用户的那句话要看这一跳原本是直连还是中继：
            // 同一句 timeout 在三处的处置完全不同（见 ConnectProgress.failureHint）。
            var pathIsDirect: Boolean? = null
            // 失败文案里的地址：直连写被控端，中继写中继入口 —— 写信令服务器会让人以为
            // 中继指向了错的机器。
            var pathTarget = "$host:$port"
            try {
                setConnectStage(ConnectStage.SIGNALING, "$host:$port")
                sig = SignalingClient(host, port, trustPlan)
                sig.connect()                       // TCP + TLS 1.3 + CA 链校验 + pin 固定
                val ping = sig.ping()               // 协议握手往返（nonce 回显）
                setConnectStage(ConnectStage.LOOKUP)
                val lookup = sig.lookup(code)       // 配对码查被控端（随机码用后失效；自设码可重复查）
                // 候选的可达性在**拨号之前**判（NYCD-144）：被控端登记的是它自己看到的地址，
                // 主控端换了网络（蜂窝 ↔ 家里 WiFi）时那个地址可能根本不在本机可达的网段里。
                // 拨出去只会换来一次 6 秒超时加一句 `failed to connect to /192.168…`。
                setConnectStage(ConnectStage.ROUTE)
                val localV4 = CandidateRouting.localV4()
                val candidatePlan = CandidateRouting.plan(lookup.candidates, localV4)
                val candidate = candidatePlan.candidate
                    ?: throw IOException(candidatePlan.reason)
                Log.i(
                    TAG,
                    "candidate plan=${candidatePlan.route} addr=${candidate.addr}:${candidate.port} " +
                        "local=${localV4.joinToString(",") { it.addr + "/" + it.prefix }} " +
                        "reason=${candidatePlan.reason}",
                )

                // 设备身份（P2.1）。本地身份照旧加载并显示指纹（它是这台手机的稳定标识），
                // 但**不再**用它去 signaling.register —— 见下面那段（rev 19 的语义变更）。
                // 身份不可用时**绝不**发占位公钥：那把字符串会让服务端以为比对过了（设计稿 §5）。
                identityLabel = ""
                var pubKey: ByteArray? = null
                var identityShort = ""
                when (val identity = KeystoreIdentityProvider().loadOrCreate()) {
                    is IdentityState.Ready -> {
                        pubKey = identity.identity.publicKeySpki
                        Log.i(TAG, "device.identity ready fingerprint=" +
                            identity.identity.shortFingerprint +
                            " tee=" + identity.identity.hardwareBacked)
                        identityShort = identity.identity.shortFingerprint
                        identityLabel = " · 身份 " + identityShort + "…"
                    }
                    is IdentityState.Absent -> {
                        // 降级成"没有身份"，日志与界面都要说清，否则事后无从判断这次没绑定。
                        Log.w(TAG, "device.identity unavailable: " + identity.reason)
                        identityLabel = " · 设备身份未就位"
                    }
                }
                val sessionId = "android-" + System.currentTimeMillis()
                // 主控端**不发** signaling.register（2026-11-30 P0）。
                //
                // 那条消息的语义是「被控端把自己登记给服务器」：candidates / session_pin /
                // pair_code 全是被控端的东西。schema_rev 19 把 pair_code 变成所有注册必填
                // 之后，主控端走这条消息只能塞进**别人的**配对码，服务端必然回
                // PAIR_CODE_REQUIRED —— 主控端与该消息不是"参数没填对"，是"根本不该发"。
                //
                // 代价说清楚：不带 pub_key 就意味着这次会话**不参与 TOFU 绑定**。这是
                // 老路径的既有行为（一直能连），而不是新引入的降级；真正的"主控端身份绑定"
                // 需要协议先有面向主控端的登记消息，不在本批范围。
                if (pubKey != null && !ControllerAuth.SHOULD_REGISTER_IDENTITY) {
                    Log.i(TAG, ControllerAuth.SKIP_LOG + " fingerprint=" + identityShort)
                    identityLabel += "·未绑定（协议无主控端登记消息）"
                }
                val boundPubKey: ByteArray? = if (ControllerAuth.bindOnConnect) pubKey else null
                sig.connectSession(sessionId, lookup.deviceId, boundPubKey)

                // 中继（schema_rev 16）：会话已经建起来，才能申请中继授权（服务器按会话两端
                // 各签一张票）。拿到授权**不等于**就走中继（NYCD-157）：候选探测已经判定可直连时，
                // 直连先用、票据留作后备；只有候选本来就不可达，或直连真的不通，才走中继。
                // 授权过期/被拒仍然是明确失败，不回落成一次静默降级。
                val pathPlan = SessionPath.plan(
                    candidatePlan,
                    requestRelayGrant(sig, sessionId),
                    System.currentTimeMillis(),
                )
                Log.i(TAG, "path plan " + pathPlan.describe())
                pathIsDirect = when (pathPlan) {
                    is SessionPath.Plan.DirectFirst -> true
                    is SessionPath.Plan.RelayFirst -> false
                    is SessionPath.Plan.Unreachable -> null
                }
                pathTarget = when (pathPlan) {
                    is SessionPath.Plan.DirectFirst -> "${pathPlan.target.addr}:${pathPlan.target.port}"
                    is SessionPath.Plan.RelayFirst -> "${pathPlan.endpoint.addr}:${pathPlan.endpoint.port}"
                    is SessionPath.Plan.Unreachable -> pathTarget
                }
                // 候选不可直连、服务器又没给中继（生产 `relay=off`）：到这里立刻失败，
                // **不拨**那条一定不可达的地址。文案直接给两条出路，而不是抛底层异常原文
                // —— 那句话说的是"连不上某个 IP"，用户据此做不了任何事。
                if (pathPlan is SessionPath.Plan.Unreachable) {
                    throw IOException(SessionPath.unreachableMessage(pathPlan, localV4))
                }
                setConnectStage(
                    ConnectStage.CHANNEL,
                    ConnectProgress.plannedTarget(pathPlan).ifBlank { "$host:$port" },
                )
                sessionChannelTarget = ConnectProgress.plannedTarget(pathPlan)

                // P2P 会话通道：身份来自配置里的 session_pins（被控端证书），不是信令那份 pins。
                // 会话身份的三级来源（schema_rev 15）：手填 > 签名 manifest/端点配置 > 信令下发。
                // 最后一项就是「用户只输 6 位码」能成立的原因：被控端在注册时上报了它自己的
                // 会话证书 pin，服务器在 lookup_reply 里回传。
                phase = "会话通道"
                // 码只算一次，交给建链：判定"空 pin 能不能放行"与"走 TLS 还是明文"用的是
                // 同一个值。以前这里只在 SRP 那一段用到它，建链那一侧拿到的是空的。
                sess = connectSessionChannel(
                    pathPlan,
                    sessionPinsForConnect,
                    fromLookup = lookup.sessionPin,
                    pairingCode = ControllerAuth.srpCode(code, srpCode),
                    // 过程文案：选路竞速的每一步都要落到连接页那一行（"同时在准备中继"、
                    // "直连不通（原因）→ 已切中继"）。用户等待时看到的字必须是事实。
                    onProgress = { line -> setConnectNote(line) },
                    // 中继与信令共享入口：信令往返就是这条腿量到的 RTT（直连不冒充它）。
                    signalingRttMs = (ping.serverAtMs - ping.sentAtMs).coerceAtLeast(0L),
                    // 打洞参数：STUN 目标就是**信令服务器自己**的 UDP 3478（自建节点默认端口）。
                    // 它不通时打洞会干净降级（`reason=stun_unreachable`），不影响下面任何一条路。
                    signalingHost = host,
                    signalingPort = port,
                    attemptIndex = attemptIndex,
                    udpOffer = buildUdpOffer(
                        sig = sig,
                        sessionId = sessionId,
                        serverHost = host,
                        // STUN 目标是一条链：显式配置 → 信令主机 → 已知可用（见 StunTargets）。
                        stun = StunTargets.candidates(endpoint?.endpoint?.stun, host),
                        baselineRttMs = (ping.serverAtMs - ping.sentAtMs).coerceAtLeast(0L),
                        // 本端内网地址：同网段那条路与"对端先拿到一个可打目标"都要它（NYCD-166）。
                        selfLocalHost = localV4.firstOrNull()?.addr.orEmpty(),
                    ),
                )

                setConnectStage(ConnectStage.FIRST_FRAME)
                val sessionRef = sess
                val echo = sessionRef.startEchoLoop(
                    onEcho = { text -> runOnUiThread { onEchoReceived(text) } },
                    onError = { e ->
                        // 读循环死了 = 这条会话结束了（socket 被中止、对端消失、系统在后台
                        // 掐断网络）。这里不能直接把人踢回连接页：用户切出去看一眼消息回来，
                        // 看到的应该是一句「会话断了、为什么、怎么重连」，而不是画面凭空消失。
                        // 保活前台服务能避免绝大部分这类断线（见 SessionForegroundService）。
                        // 文案按原因分开（SessionDropNotice）：宿主单会话是真的，但「配对码只能用
                        // 一次」只对服务器随机码成立，自设配对码长期有效、断开重连不需要换码。
                        val detail = e.message ?: e.javaClass.simpleName
                        Log.w(TAG, "session read loop died: ${e.javaClass.simpleName}: $detail", e)
                        runOnUiThread {
                            if (connected) applyEffects(lifecycle.sessionDied(detail))
                        }
                    },
                )

                val sigRef = sig
                runOnUiThread {
                    rememberConnection(
                        "$host:$port",
                        ConnectionHistory.Mode.SIGNALING,
                        ConnectionHistory.Result.SUCCESS,
                    )
                    signaling = sigRef
                    session = sessionRef
                    echoThread = echo
                    attachFileTransfer(sessionRef)
                    enterRealSession(host, port, sigRef, ping, lookup, candidate)
                }
            } catch (e: Exception) {
                try { sess?.close() } catch (_: Exception) { }
                try { sig?.close() } catch (_: Exception) { }
                runOnUiThread {
                    videoPath.release()
                    busy = false
                    rememberConnection(
                        "$host:$port",
                        ConnectionHistory.Mode.SIGNALING,
                        ConnectionHistory.Result.FAILED,
                    )
                    // 握手失败：没有会话可保活，撤掉前台服务与通知。
                    applyEffects(lifecycle.connectFailed())
                    val detail = e.message ?: e.javaClass.simpleName
                    // 界面文案之外补一行日志：UI 在锁屏/无人值守时看不到，事后排查只能靠 logcat。
                    Log.w(TAG, "connect failed: $detail")
                    // 先把「停在哪一级」写死，再写错误原因：用户看到的两行合起来就是
                    // 「卡在哪里 + 下一步做什么」。
                    connectStatus.text = ConnectProgress.failureStatus(connectStage, direct = pathIsDirect)
                    connectStatus.visibility = View.VISIBLE
                    // 硬预算到点有它自己的事实：它发生在「这次连接期间 App 退到过后台」之后吗？
                    // 这一位决定文案说「本端可能被挂起」还是「对端没回应」——两者下一步完全不同。
                    val deadline = e.findCause<LegDeadline.Expired>()
                        ?: e.suppressed.filterIsInstance<LegDeadline.Expired>().firstOrNull()
                    if (deadline != null) {
                        // 界面之外留一行证据：切走/锁屏时用户看不到任何字，事后只能靠 logcat。
                        Log.w(
                            TAG,
                            "channel_deadline budget_ms=${deadline.budgetMs} stage=${deadline.stage} " +
                                "backgrounded=$connectWentBackground direct=$pathIsDirect",
                        )
                    }
                    // 「这一句算哪一种失败」交给纯函数判断（超时 / 阶段化诊断 / 补充事实），这里不拼字。
                    val failureHint = ConnectProgress.failureText(
                        e,
                        ConnectProgress.FailureContext(
                            stage = connectStage,
                            detail = detail,
                            target = pathTarget,
                            direct = pathIsDirect,
                            wasBackgrounded = connectWentBackground,
                        ),
                    )
                    // 身份变了不是「连不上」，是「要不要继续」（方案 §P0：提示 + 一键继续，不阻断）。
                    // 这一支必须排在 TLS_PIN_MISMATCH 之前：两者都是 CertificateException，
                    // 混在一起处理就会把「换过证书」报成「你填错了 pin」。
                    val declined = e.findCause<FirstUseDeclinedException>()
                    if (declined != null) {
                        showError(ServerPinPolicy.DECLINED_MESSAGE)
                        renderState()
                        return@runOnUiThread
                    }
                    val changed = e.findCause<TlsIdentityChangedException>()
                    if (changed != null) {
                        Log.w(
                            TAG,
                            "tls.identity_changed addr=${changed.addr} " +
                                "old=${changed.knownPin} new=${changed.presentedPin}",
                        )
                        showError(
                            "服务器身份变了：上次 ${TofuStore.prefix(changed.knownPin)}，" +
                                "这次 ${TofuStore.prefix(changed.presentedPin)}（已弹窗询问是否继续）",
                        )
                        promptIdentityChange(changed) {
                            recordTofu(changed.addr, changed.presentedPin)
                            attemptConnect(simulated = false)
                        }
                        renderState()
                        return@runOnUiThread
                    }
                    val mismatch = e.findCause<TlsPinMismatchException>()
                    if (mismatch != null) {
                        Log.w(TAG, "tls.pin_mismatch actual=${mismatch.actual} expected=${mismatch.expected}")
                    }
                    showError(
                        when {
                            // 码相关失败单独给口径：随机码一次性、自设码长期有效。
                            // 混进「连接失败：<原始异常>」里，用户只会看到一串码。
                            // RATE_LIMITED 也走这里（2026-12-10，COL-242）：它的文案带「配对码」，
                            // 以前被当成码错，实际只是「等十几秒再试」。
                            detail.contains("PAIR_CODE") || detail.contains("RATE_LIMITED") -> {
                                val notice = SessionDropNotice.forConnectFailure(detail)
                                "${notice.title}：${notice.guidance}"
                            }
                            // 兜底句不贴 pin 诊断（COL-259）：认不出来的失败与 pin 无关。
                            // pin 那句只在真的 pin 校验失败的两支里出现（mismatch != null）。
                            mismatch == null -> failureHint
                            phase == "会话通道" ->
                                "连接失败：这台被控端的会话证书 pin 变了（换机器、换证书、重装都会换）。" +
                                    "点下面的「清除会话 pin」后重连 —— 会话身份会由被控端重新下发；" +
                                    "手填过 pin 的话也要先清掉。"
                            else ->
                                "连接失败：${mismatch.message}。" +
                                    "这一跳的 pin 是这台服务器在列表里的那一条（或签名 manifest 为它签的），" +
                                    "必须与服务端出示的身份一致；确实换了证书就在列表里编辑这台、更新 pin。" +
                                    mismatchHint(host, port)
                        }
                    )
                    renderState()
                }
            }
        }.apply { name = "nycdesk-connect"; isDaemon = true }.start()
    }

    /**
     * 向信令申请中继授权；返回 null = **本服务器没有启用中继**（RELAY_REQUIRED，或旧服务端
     * 不认识 105 → VERSION_UNSUPPORTED），调用方按既有行为走直连候选。
     *
     * 为什么把"服务器没中继"和"中继失败"分开：前者是部署事实（这台服务器不提供这条路），
     * 后者是故障（票过期/被拒/连不上）。前者必须静默走直连，后者必须报出来 ——
     * 把后者也当成"那就直连吧"，用户在 NAT 后面只会看到一次莫名其妙的超时。
     * "没有授权"这一支的判定在 [SignalingClient.requestRelay] 里（它认识那两个错误码），
     * 这里只负责记一行日志并交回 null。
     */
    private fun requestRelayGrant(sig: SignalingClient, sessionId: String): RelayEndpoint? {
        val grant = sig.requestRelay(sessionId) ?: run {
            Log.i(TAG, "relay not offered by server: falling back to direct candidates")
            return null
        }
        // 票据内容不进日志：只记"授权到了、给到哪、什么时候过期"。票据是一次性凭据，
        // 写进 logcat 等于把"再连一次"的能力留在设备上（与 native relay_prelude 同一纪律）。
        Log.i(TAG, "relay grant received addr=${grant.addr}:${grant.port} expires_at_ms=${grant.expiresAtMs}")
        return RelayEndpoint(
            addr = grant.addr,
            port = grant.port,
            token = grant.token,
            // 服务器按会话填 session_id；缺省时用本次申请的，避免"空 session_id"变成
            // 一个到中继才暴露的 role/session 不匹配。
            sessionId = grant.sessionId.ifBlank { sessionId },
            expiresAtMs = grant.expiresAtMs,
        )
    }

    /**
     * 建立 P2P 会话通道，并把"这条路凭什么算可信"写进界面状态。
     *
     * 判定与拨号本身在 [SessionChannel.openPlanned]：它按 [SessionPath.Plan] 先拨直连、
     * 直连不通才回落中继。这里只负责取值与写回界面字段 —— 回落之后，
     * [sessionChannelTarget] 与 [sessionPathNote] 必须改写成"从哪条路掉下来的"，
     * 否则面板会显示"中继"却没有一个字解释为什么同网段没走直连。
     */
    /**
     * 本次会话的打洞参数（NYCD-158）。
     *
     * STUN 目标缺省是**信令服务器自己**的 UDP 3478（自建节点的默认形状），也可以在
     * endpoint 配置里用 `"stun": "host:port"` 单独指定（见 [StunTargets]）——
     * 用户那台手机服务器没放行 UDP 时，这一项是他自己就能做的绕过。
     * 那台机器 3478/UDP 没开（实测无回包）时，打洞会以 `reason=stun_unreachable` 干净降级，
     * 一条包都不多打 —— 这是"中继只兜底"失败时的正确姿势，而不是把会话拖住。
     *
     * 票据由**主控端**生成（schema：被控端回填，0 = 还没看到主控端）；断线重连必须换新票据。
     */
    private fun buildUdpOffer(
        sig: SignalingClient,
        sessionId: String,
        serverHost: String,
        stun: List<PunchAddress>,
        baselineRttMs: Long,
        selfLocalHost: String,
    ): P2pChannel.Offer {
        val ticket = java.security.SecureRandom().nextLong()
        // 打洞端点只构造一份：STUN 前（observed 为空）与 STUN 后各提交一次。
        val endpointOf = { stun: StunProbeResult?, selfLocal: PunchAddress? ->
            com.nycdesk.app.protocol.PunchEndpoint(
                observedAddr = stun?.mapped?.host ?: "",
                observedPort = stun?.mapped?.port ?: 0,
                // 本端内网候选（schema_rev 25）：端口是刚开的那张 UDP socket 的绑定端口。
                // 以前这里恒为空 —— 同网段那条路与 peer-reflexive 的第一枪都没有目标。
                localAddr = selfLocal?.host ?: "",
                localPort = selfLocal?.port ?: 0,
                supports = true,
                mapping = stun?.mapping?.name ?: NatMapping.Unknown.name,
                ticket = ticket,
            )
        }
        return P2pChannel.Offer(
            stunTargets = stun,
            signalingHost = serverHost,
            // 对端端点要等 STUN 之后交换，这两个占位值不会参与打洞（见 onProbed）。
            peerObserved = PunchAddress("", 0),
            peerLocal = PunchAddress("", 0),
            peerSupports = true,
            peerMapping = NatMapping.Unknown,
            localMapping = NatMapping.Unknown,
            ticket = ticket,
            selfLocalHost = selfLocalHost,
            // 信令 RTT 是"老路径"的实测基线：面板那行据此说明 UDP 到底快了没有。
            baselineRttMs = baselineRttMs.takeIf { it > 0 },
            // 只发不等：对端立刻开始自己的 STUN，两端探测并行（见 Offer.onLocalReady）。
            onLocalReady = { selfLocal -> sig.submitPunchOffer(sessionId, endpointOf(null, selfLocal)) },
            onProbed = { stun, selfLocal ->
                when (val exchanged = sig.punchExchange(sessionId, endpointOf(stun, selfLocal))) {
                    is PunchExchange.Result.Peer -> PunchPeer(
                        observed = PunchAddress(exchanged.endpoint.observedAddr, exchanged.endpoint.observedPort),
                        // 本机候选（schema_rev 25）。对端没上报时为空，`PunchLoop` 就只打 observed ——
                        // 老对端的行为与 rev 24 完全一致。
                        local = PunchAddress(exchanged.endpoint.localAddr, exchanged.endpoint.localPort),
                        supports = exchanged.endpoint.supports,
                        mapping = when (exchanged.endpoint.mapping) {
                            "EndpointIndependent" -> NatMapping.EndpointIndependent
                            "AddressDependent" -> NatMapping.AddressDependent
                            "AddressPortDependent" -> NatMapping.AddressPortDependent
                            else -> NatMapping.Unknown
                        },
                    )
                    is PunchExchange.Result.Failure -> {
                        Log.w(TAG, "punch exchange failed: ${exchanged.reason}")
                        null
                    }
                }
            },
        )
    }

    private fun connectSessionChannel(
        plan: SessionPath.Plan,
        pins: List<String>,
        fromLookup: String,
        pairingCode: String?,
        /** 选路竞速的过程文案（每一步一行），见 [SessionChannel.openPlanned] 的 onProgress。 */
        onProgress: ((String) -> Unit)? = null,
        /** 信令往返毫秒（中继与信令共享入口，用它当中继那条腿的 RTT；0 = 没量到）。 */
        signalingRttMs: Long = 0,
        udpOffer: P2pChannel.Offer?,
        /** 信令主机与端口：中继与信令共享入口，这条是**本次会话已验证通**的那条路。 */
        signalingHost: String,
        signalingPort: Int,
        /** 0 = 首次连接；>0 = 换网/掉线后的重连（面板要说明三态与原因）。 */
        attemptIndex: Int,
    ): SessionClient {
        // 中继候选链（2026-12-07 现场）：广告地址 → 信令主机:入口端口。
        // 服务端曾把中继广告成它自己的全局 IPv6，用户在 5G 上 NoRouteToHost；而信令正是经
        // 入口端口连上来的 —— 那条路在同一秒里是好的，不能因为广告地址不可达就报"中继不可用"。
        val relayGrant = when (plan) {
            is SessionPath.Plan.RelayFirst -> plan.endpoint
            is SessionPath.Plan.DirectFirst -> plan.relayFallback
            is SessionPath.Plan.Unreachable -> null
        }
        val relayTargets = relayGrant?.let { RelayTargets.chain(it, signalingHost, signalingPort) }.orEmpty()
        val opened = try {
            SessionChannel.openPlanned(
                plan = plan,
                configuredPins = pins,
                // 只交**用户手填**的那个 pin。[autoSessionPin] 是应用自己填进框里的值
                // （预填的配置层 pin、或上次沿用下来的一条），它对这台服务器没有任何人的判断：
                // 当它压过 lookup 刚下发的会话身份时，用户看到的就是一条他无法理解的
                // TLS_PIN_MISMATCH —— 换被控端、换手机、覆盖安装后都长这样。
                typedPin = PinField.typed(sessionPinInput.text.toString(), autoSessionPin).orEmpty(),
                fromLookup = fromLookup,
                pairingCode = pairingCode,
                allowPlaintext = DevTrust.allowPlaintext(),
                udpOffer = udpOffer,
                relayTargets = relayTargets,
                onProgress = onProgress,
            )
        } catch (e: SessionChannel.RefusedException) {
            // 审计口径与宿主/桌面壳对齐（2026-12-01，NYCD-82）：一条会话有没有身份证据，
            // 日志里必须能直接读出来，而不是从"没看到 srp_ok"里反推。
            Log.w(TAG, "auth mode=refused reason=session_identity_missing")
            throw e
        }
        // 同一条审计的另一半：这次会话凭什么是可信的（SRP 认过 / 对端没要求 / 没有码）。
        when (opened.srp) {
            is SessionClient.SrpResult.Ok -> Log.i(TAG, "auth mode=srp role=client")
            is SessionClient.SrpResult.NotRequired ->
                Log.w(TAG, "auth mode=unauthenticated reason=host_sent_traffic_before_challenge")
            is SessionClient.SrpResult.Failed -> Unit // open() 已经抛出了失败原因
            null -> Log.w(TAG, "auth mode=unauthenticated reason=no_pair_code")
        }
        sessionBadge = opened.badge
        // 打洞那一行：成功是 `path=udp_punched rtt=…gain=…`，失败是
        // `path=udp_fallback stage=… reason=…`。两行都原样进面板 —— 用户反馈"连不上"时，
        // 这是他唯一能给的信息（卡在 STUN、打洞还是流上的 TLS，三种处置完全不同）。
        sessionUdpLine = opened.client.udpPathLine ?: opened.client.udpFallbackLine
        sessionTransportLabel = opened.label
        sessionRouteKind = opened.route
        val fellBack = opened.fallback
        // 重连那一行：三态（打洞/中继/直连）+ 原因。首次连接（attemptIndex=0）返回空串，
        // 原有那行不变。原因优先取打洞失败行里的稳定词，其次取中继候选链的 tried 记录，
        // 最后才是"直连失败"的回落说明。
        val reconnectKind = ReconnectPath.kind(opened.client.viaUdpPunched, opened.client.viaRelay)
        val reconnectReason = ReconnectPath.reasonOf(opened.client.udpFallbackLine)
            ?: opened.client.relayTriedLine
            ?: fellBack
        val reconnectLine = ReconnectPath.line(attemptIndex, reconnectKind, reconnectReason)
        if (reconnectLine.isNotEmpty()) {
            Log.i(TAG, "reconnect " + reconnectLine)
        }
        // 连上之后那一行写**实际**路径与真的量到的 rtt（NYCD-167）：打洞有自己的 RTT，
        // 中继用信令往返（同一个入口），直连在会话层没有测量点就明写"未测量"。
        val candidateLabel = plan.candidate?.let { "${it.addr}:${it.port}" } ?: "$signalingHost:$signalingPort"
        val pathLabel = if (opened.client.viaRelay) {
            relayGrant?.let { "${it.addr}:${it.port}" } ?: candidateLabel
        } else {
            candidateLabel
        }
        val pathRttMs = when {
            opened.client.viaUdpPunched -> opened.client.udpPunchRttMs
            opened.client.viaRelay -> signalingRttMs
            else -> null
        }
        // 音频延迟分段里的"网络"一栏只能来自实测：打洞走 UDP RTT、中继走信令往返。
        // 直连（明文/TCP）在会话层没有测量点，这里留 0 = 未测量，宁可那一栏写"未知"，
        // 也不用一个编出来的数把 e2e≈ 变得不可反驳。
        audioPlayer.rttMs = (pathRttMs ?: 0L).toInt()
        val connectedLine = ConnectProgress.connectedLine(
            viaPunch = opened.client.viaUdpPunched,
            viaRelay = opened.client.viaRelay,
            target = pathLabel,
            rttMs = pathRttMs,
        )
        Log.i(TAG, "path connected " + connectedLine)
        sessionPathNote = listOfNotNull(connectedLine, reconnectLine.ifEmpty { fellBack })
            .joinToString(" · ")
        if (fellBack != null && plan is SessionPath.Plan.DirectFirst) {
            val relay = plan.relayFallback
            sessionChannelTarget = if (relay == null) {
                "${plan.target.addr}:${plan.target.port}（直连不通）"
            } else {
                "${plan.target.addr}:${plan.target.port} 直连失败 → " +
                    "${relay.addr}:${relay.port}（中继）"
            }
        }
        return opened.client
    }

    /**
     * 把文件传输挂到这一次会话上：入站消息走读线程回调，出站走 [SessionFileTransport]。
     *
     * 为什么每条会话重建一个控制器：写队列属于 SessionClient（一个连接一个实例），
     * 复用一个控制器会让上一场的进度条接着下一场跑。
     */
    private fun attachFileTransfer(client: SessionClient) {
        fileTransfer?.stop()
        remoteBrowser = null
        fileManagerView?.onRemoteSnapshot(
            FmRemoteSnapshot(available = false, reason = "会话已结束：重新连上被控端再浏览对方文件"),
        )
        val controller = FileTransferController(
            transport = SessionFileTransport(client),
            onChanged = { snapshot -> runOnUiThread { renderFileSnapshot(snapshot) } },
            // 下载落盘在**应用专属**目录：不需要任何存储权限，卸载 App 一并清掉，
            // 而且路径用户能在文件管理器里找到（界面上会把它原样显示出来）。
            downloads = getExternalFilesDir(Environment.DIRECTORY_DOWNLOADS),
        )
        val browser = RemoteFileBrowser(
            transport = SessionFileTransport(client),
            onChanged = { snapshot -> runOnUiThread { renderRemoteDir(snapshot) } },
        )
        // 远端写操作（建/删/改名/移动）：同一会话、同一传输通道。应答从 onFileOps 进来，
        // 能力层按「一次只等一条」配对（契约 §4：应答回显 path，按请求顺序返回）。
        fileOps = FmRemoteOperations(SessionFileTransport(client), main)
        client.onFileOps = { message -> fileOps?.onMessage(message) }
        remoteBrowser = browser
        client.onFileMessage = { message -> controller.onFileInbound(message) }
        // 浏览应答与"取哪个文件"的失败回包：前者进浏览器，后者落成传输面板里的一行
        // （用户点的是列表里的「下载」，失败就该在列表附近说清楚，而不是静默）。
        client.onFileBrowse = { message ->
            when (message) {
                is com.nycdesk.app.protocol.FileBrowseMsg.Inbound.List -> browser.onMessage(message)
                is com.nycdesk.app.protocol.FileBrowseMsg.Inbound.GetFailed -> {
                    val failure = message.failure
                    runOnUiThread {
                        controller.onDownloadFailure(failure.path, failure.errorCode, failure.message)
                    }
                }
            }
        }
        controller.start()
        fileTransfer = controller
        renderFileSnapshot(FileTransferSnapshot())
        renderRemoteDir(RemoteDirSnapshot())
    }

    /**
     * 会话已经建立：两套连接（信令 / 直连）共用这一段界面收尾。
     *
     * 参数可空是刻意的：直连没有信令连接、没有 lookup 回包、没有 ping 往返，
     * 也没有候选地址。为直连另写一份「省略掉这些字段」的收尾函数，会有两份 30 行的
     * 界面代码各自漂移 —— 而它们要摆的界面是同一块。
     *
     * @param directOpened 直连时的那条会话（带 SRP 结果与链路标签）；信令路径为 null。
     */
    private fun enterRealSession(
        host: String,
        port: Int,
        sig: SignalingClient?,
        ping: Reply.Ping?,
        lookup: Reply.Lookup?,
        candidate: Candidate?,
        directOpened: SessionChannel.Opened? = null,
    ) {
        busy = false
        connected = true
        // 连接页那一行只描述"还没连上"的过程；会话页自己有首帧占位。
        connectStatus.visibility = View.GONE
        // 会话已经在线：保活服务保持运行（从握手阶段就在跑），这里只把状态记进状态机。
        applyEffects(lifecycle.sessionReady())
        // 落地在**控制页**而不是画面（COL-267，用户原话「连接后不直接进入远程桌面」）：
        // 视频解码、摄像头、麦克风都由用户在控制页逐条打开，连上这一刻一条都不发。
        enterControlUi()
        // 会话的媒体回调在这里挂上：声音/摄像头/文件都可能在**没进画面**时被打开，
        // 回调晚挂一拍，用户在控制页点开声音就听不见（包到了没人接）。
        attachSessionStreams()
        val rtt = ping?.let { (it.serverAtMs - it.sentAtMs).coerceAtLeast(0) }
        // SRP 的结果优先取这条会话自己报的（直连用这个），其次才是全局那一位（信令路径）。
        val srpOk: Boolean? = when (val srp = directOpened?.srp) {
            is SessionClient.SrpResult.Ok -> true
            is SessionClient.SrpResult.Failed -> false
            is SessionClient.SrpResult.NotRequired, null -> if (directOpened == null) sig0SrpState() else null
        }
        // 会话真正建立了才记「上次成功的配对码」（CON-05 信任持久化）：退出重进后预填，
        // 不再要求重新配对。只记信令路径（直连的 pin 有自己的簿：KEY_DIRECT_PIN），
        // 且 SRP 明确失败时不记 —— 失败的码记下来等于下次连上别人的会话。
        if (sig != null && srpOk != false) {
            lastAttemptedPairCode?.takeIf { it.isNotBlank() }?.let { code ->
                getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
                    .edit()
                    .putString(KEY_LAST_PAIR_CODE, code)
                    .apply()
            }
        }
        val srpLabel = when (srpOk) {
            true -> " · SRP-6a 已验"
            false -> " · SRP 失败"
            null -> ""
        }
        // 两段传输各自如实报：信令（TLS+链+pin）与会话通道（TLS+pin）。
        // 会话通道的协议版本取自这次握手的实际结果，不是写死的"TLS"字样。
        unencryptedBadge.text = sessionBadge ?: ""
        unencryptedBadge.visibility = if (sessionBadge != null) View.VISIBLE else View.GONE
        val meta = mutableListOf("$host:$port")
        if (sig != null) {
            meta += "信令 TLS ${sig.negotiatedProtocol ?: "?"}"
            sig.verifiedPin?.let { meta += "pin 已校验(${it.take(12)}…)" }
        }
        if (directOpened != null) {
            meta += "直连（不经服务器）"
            directOpened.client.verifiedPin?.let { meta += "被控端 pin 已校验(${it.take(12)}…)" }
        }
        // 设备 ID 与 STUN 候选不再拼进这一行（用户 2026-12-18 三问：必须吗 / 客户需要吗 /
        // 没有它软件能达到要求吗 —— 三条都答不全）。设备 ID 在设置页「设备信息」里有一份可复制的，
        // STUN 候选是排障信息，属于连接日志，不该常驻在会话卡里。
        val channelTarget = sessionChannelTarget.ifBlank {
            candidate?.let { "${it.addr}:${it.port}" } ?: "$host:$port"
        }
        meta += "P2P $sessionTransportLabel $channelTarget"
        rtt?.let { meta += "RTT ${it}ms" }
        sessionUdpLine?.let { meta += it }

        val metaLine = meta.filter { it.isNotBlank() }.joinToString(" · ") + srpLabel + identityLabel
        sessionMeta.text = metaLine
        // 控制页那一行写同一句话（对端 / 链路 / RTT）：两个页面各拼一份迟早不一致。
        if (::controlMetaText.isInitialized) controlMetaText.text = metaLine
        // 屏表：空/单屏时选择器整行隐藏，输入 display_id 保持 0（与既有行为一致）；
        // 多屏时把上次的选择下发给被控端，并让每条输入带上同一个 id。
        // 直连没有 lookup，被控端的屏表由它自己上报（applyDisplays 收到空表就隐藏选择器）。
        applyDisplays(lookup?.displays.orEmpty())
        // 信息面板要显示「被控端是谁」：完整 id 太长，面板里按短指纹显示（见 SessionInfoText）。
        peerDeviceId = lookup?.deviceId ?: ""
        session?.displayId = selectedDisplayId
        if (selectedDisplayId != 0) {
            session?.let { s -> sendControl("切目标屏") { s.requestDisplay(selectedDisplayId) } }
        }
        // PARTIAL 占位在首帧真正上屏前一直显示，期间由 videoDiagTick 每秒补一行读数。
        coordReadout.text = "坐标：—  ·  已连接  ·  已发送 0 / 回显 0"
        // 解码器**不在这里**起（COL-267）：用户还没点「远程桌面」，这时解码就是「自动进入画面」
        // 的另一半 —— 见 [enterPictureUi]。首帧占位与每秒读数也随之挪过去。
        // 解锁服务真值：一进会话就问一次（SCM 实查）。不问的话底栏那一格会停在「不知道」，
        // 用户第一次点它只会得到「正在查询」—— 那是可以避免的一次等待。
        requestUnlockServiceState()
        applyMediaUi()
        renderState()
        Toast.makeText(
            this,
            if (directOpened != null) "已连接（直连，不经服务器）" else "已连接（真实握手）",
            Toast.LENGTH_SHORT,
        ).show()
    }

    /**
     * 把「为什么还没画面」的读数写进 PARTIAL 占位。
     *
     * 三类原因必须能分开，否则现场只能猜：帧没到（收帧 0）、帧到了但解码器没起来
     * （解码器: 未启动）、解码器报错（解码器: 错误: …）。旧版这些只在 logcat 里，
     * 用户拿不到，等于没有——而这块占位是没画面时唯一确定会显示的东西。
     *
     * 只在占位可见时写：首帧上屏后它已经 GONE，再改文本没有意义。
     */
    /**
     * 首帧兜底的一拍：解码器起来 1 秒还没有任何输出帧，就主动向被控端要一颗 IDR。
     *
     * 为什么是"按时间"而不是"按丢帧"：现场第二种形态是 `收帧 30 · 首帧=无` —— 帧在到，
     * 但一个 IDR 也没有，闸门只能一直等；这时没有任何"丢了什么"可以当触发条件，只有时间。
     * 日志同时把"等了多久、收到了几帧、解码器起没起来"写在一行里（`first_frame=none`），
     * 下一条现场读数不必再靠推理。`reason=no_output` 只说明"还没有输出帧"；重问的节拍由
     * [FirstFrameWatchdog] 退避（1s→2s→4s→8s→10s），所以 `waited_ms` 可以是几十秒 ——
     * 那不是"每秒都在要"，2026-12-05 现场那 59 次重问已经不再可能。
     */
    private fun watchFirstFrame() {
        if (!connected) return
        val now = SystemClock.elapsedRealtime()
        // 谁在等首帧由 [VideoReceivePath] 判：**每一块新解码器**都有自己的等待，
        // 不能拿「这场会话上过屏没有」当判据 —— 那样锁屏解锁之后（会话早就上过屏）
        // 这条兜底永远不会跑，现场就是 `first_frame=none` 打完第一次之后再也不出声。
        if (!videoPath.poll(now)) return
        val waited = now - videoPath.waitingSinceMs()
        val sess = session
        val path = videoPath.stats()
        Log.w(
            TAG,
            "first_frame=none reason=no_output waited_ms=$waited" +
                " frames=${sess?.frameCount ?: 0} drop_timeout=${sess?.droppedTimeout ?: 0}" +
                " drops_keyframe=${sess?.droppedKeyframes ?: 0}" +
                " decoder=${videoPath.decoder() != null} rebinds=${path.rebinds}" +
                " fed=${path.fed} csd=${if (path.decoderHasCsd) 1 else 0}" +
                // 参数集在不在手上 = 新解码器能不能自己初始化。`absent` 时换 Surface 必然黑屏，
                // 而这一格以前在日志里没有，2026-12-11 的现场只能靠推理分开"没输入"和"输入缺参数集"。
                " params=${if (path.hasParameterSets) "cached" else "absent"}" +
                " size=${remoteVideoSize ?: "unreported"}" +
                " request=keyframe_request",
        )
    }

    /**
     * 光标通道的每秒读数（验收口径）：`cursor_rx rows/s=… total=… shapes=… cached=… delta=… baked=…`。
     *
     * 为什么要这一行：验收要证明的是「视频 3 fps 时光标仍按 60 Hz 量级在动」。它给两个数：
     * 每秒收到的条数，以及**相邻两条之间的归一化位移**（位移为 0 = 指针其实没动，
     * 只有条数没有位移就是"看起来很忙"）。它只在真收到过光标消息时打，不刷屏。
     */
    private fun logCursorRate() {
        if (!connected) return
        val now = SystemClock.elapsedRealtime()
        if (now - cursorLogAtMs < CURSOR_LOG_INTERVAL_MS) return
        val first = cursorLogAtMs == 0L
        cursorLogAtMs = now
        if (first) return  // 第一拍只起算窗口，不给出一个 0.0/s 的假读数
        val stats = cursorChannel.stats(rollWindow = true)
        if (stats.rows == 0L) return
        val sess = session
        Log.i(
            TAG,
            // 格式串必须**一个**字面量、占位符个数与实参一一对得上：`"a" + "b".format(...)` 里的
            // `.format` 只作用于 "b"，实参却从第一个开始对位 —— 少一个 `%d`/多一个实参，都会让某个
            // `%d` 吃到一个 Double，抛 IllegalFormatConversionException 把整条会话读循环打死
            // （2026-12-09 模拟机现场：`died: ... d != java.lang.Double`，画面还在动、消息全停）。
            // pts/presented 一并打：光标要落在 `pts <= 已上屏帧的 pts` 之后，这两个数对不上就会
            // 一直不落地（画面静止时尤其明显）。
            ("cursor_rx rows/s=%.1f rows=%d total=%d.%d cached=%d req=%d delta=%d at=%d,%d " +
                "stale=%d baked=%d video_fps=%.1f pts=%d presented=%d").format(
                    stats.rowsPerSecond, stats.rows, sess?.cursorRows ?: 0L, sess?.cursorShapes ?: 0L,
                    stats.shapesCached, stats.shapeRequests, stats.lastDeltaNorm,
                    stats.lastXNorm, stats.lastYNorm, stats.droppedStale,
                    if (stats.cursorBaked) 1 else 0, infoRate.fps(),
                    stats.lastPtsUs, stats.presentedPtsUs,
                ),
        )
    }

    private fun updateVideoPlaceholder() {
        if (videoPlaceholder.visibility != View.VISIBLE) return
        val sess = session
        if (sess == null) {
            videoPlaceholder.text = PARTIAL_HEADER
            return
        }
        videoPlaceholder.text = videoPlaceholderText(
            VideoDiagSnapshot(
                frameCount = sess.frameCount,
                firstFrameRendered = firstFrameRendered,
                droppedTimeout = sess.droppedTimeout,
                droppedMismatch = sess.droppedMismatch,
                droppedStream = sess.droppedStream,
                droppedOverflow = sess.droppedOverflow,
                decoderStarted = videoPath.decoder() != null,
                size = remoteVideoSize,
                error = decoderErrorText,
            )
        )
    }

    /**
     * 挂接媒体帧回调并启动解码器。SurfaceView 的 surface 可能尚未创建，
     * 用 SurfaceHolder.Callback 在 surfaceCreated 时再 configure MediaCodec。
     */
    /**
     * 挂接这条会话的媒体回调（COL-267）。
     *
     * 为什么与「起解码器」拆开：声音（被控端麦克风下行）的包回调原先写死在起解码器那一段里，
     * 而那段只在**进画面**时跑。控制页上把「声音」打开，包照常到、回调却没人接 ——
     * 按钮写着「已开」（回执是真的），用户听到的是沉默。会话回调属于**会话**，
     * 画面与解码器属于**画面**，两件事从这一批起各自有入口。
     */
    private fun attachSessionStreams() {
        val sess = session ?: return
        // 可视区的回答在这里落地：收到 ack 才知道被控端实际裁了哪一块、输出多大。
        sess.onViewportAck = { ack -> onViewportAck(ack) }
        // 光标通道（schema_rev 26）：新会话从零开始 —— 形状缓存也清（shape_id 是**被控端**
        // 的内容哈希，换一台机器同一个 id 未必是同一张位图）。
        cursorChannel.reset()
        cursorOverlay.show(null)
        sess.onSessionStart = { baked ->
            cursorChannel.setCursorBaked(baked)
            Log.i(TAG, "cursor_start baked=${if (baked) 1 else 0}")
            runOnUiThread { cursorOverlay.show(null) }
        }
        sess.onCursor = { cursor ->
            cursorTransformVersion = cursor.transformVersion
            val presented = lastPresentedPtsUs
            if (cursorChannel.onCursor(cursor, presented)) {
                cursorChannel.takeShapeRequest().takeIf { it != 0L }?.let { sess.requestCursorShape(it) }
                runOnUiThread { cursorOverlay.show(cursorChannel.placement()) }
            } else {
                cursorChannel.takeShapeRequest().takeIf { it != 0L }?.let { sess.requestCursorShape(it) }
            }
            logCursorRate()
        }
        sess.onCursorShape = { shape ->
            cursorChannel.onShape(shape)
            runOnUiThread { cursorOverlay.show(cursorChannel.placement()) }
        }
        // 运行期回退（schema_rev 27，COL-228）：被控端把指针切回烘焙（或明确说"它没烘"）。
        // 一条日志 + 一次落地就够了 —— 画不画的最终判据仍在 CursorChannel 里（§3.7 双指针）。
        sess.onCursorFallback = { baked, reason, lastSeq ->
            cursorChannel.setCursorBaked(baked, lastSeq)
            Log.i(TAG, "cursor_fallback reason=$reason baked=${if (baked) 1 else 0} last_seq=$lastSeq " +
                "enabled=${if (cursorChannel.enabled) 1 else 0}")
            runOnUiThread { cursorOverlay.show(cursorChannel.placement()) }
            // 恢复：回退把被控端的通道置成未激活，重新声明一次支持就能再激活（不许锁死）。
            // 1 秒延迟避开"断流 → 立刻重试 → 再断流"。
            if (!baked) viewportHandler.postDelayed({ if (connected) session?.requestCursorChannel() }, 1000L)
        }
        // 远端音频：读线程只投递，解码与播放都在 AudioPlayer 自己的线程。
        sess.onAudioPacket = { packet ->
            audioPlayer.push(AudioPlayer.Packet(packet.seq, packet.aac, packet.durationMs))
        }
        // 摄像头那一路（stream_id=1）：一块画布、一个解码器、一个分发口。
        //
        // 判据只有「有没有绑着解码器」（NYCD-263）：画布只有一个，它的显隐由
        // [applyCameraCanvas] 跟着开关状态推，所以这里不需要（也不许）再看任何可见性。
        // 2026-12-14 之前这一条判的是画面页那块浮动小窗是否可见 —— 用另一个页面上的一个
        // View 决定「帧到不到控制页的画布上」。
        sess.onCameraFrame = { frame ->
            cameraShownFrames = sess.cameraFrames
            cameraRecorder?.offer(frame)
            cameraPlayback.submit(frame)
        }
        sess.onFrame = { frame ->
            // 桌面流自己的参数集与录像（用户 2026-12-15：「远程画面里面的截图/录像必须是对远程桌面」）。
            desktopSets.observeAnnexB(frame.annexB)
            screenRecorder?.offer(frame)
            // 解码器可能正在重建（surface 刚回来）：这一帧直接丢，等新解码器起来后由下一个
            // IDR 接上，而不是把帧塞进一个已经不存在的解码器。
            videoPath.onFrame(frame)
            // 帧率与码率都从这一条事件流算（同一个时钟）：两条时钟混用会让读数在
            // 转屏/回后台之后跳一段。窗口 1 秒，用户看的是「现在流畅吗」。
            hadSession = true
            autoReconnectAttempt = 0
            infoRate.sample(SystemClock.elapsedRealtime(), frame.annexB.size)
            val n = sess.frameCount
            if (n == 1 || n % 10 == 0) {
                runOnUiThread {
                    videoStats.visibility = View.VISIBLE
                    // 分类显示：现场判断"没画面"时，是丢关键帧还是串帧/流号越界，
                    // 一眼可分（用户念一句就够，不用翻 logcat）。
                    videoStats.text = "收帧 $n · drop 超时=${sess.droppedTimeout} " +
                        "错片=${sess.droppedMismatch} 流=${sess.droppedStream} 溢出=${sess.droppedOverflow}"
                }
            }
        }
    }

    /**
     * 起画面：首帧兜底、光标通道声明、可视区上报与解码器都在这里。
     *
     * 只有「远程桌面」这一条入口会调它 —— 连上就调，等于「连上自动进画面」。
     */
    private fun startVideoDecoder() {
        val sess = session ?: return
        firstFrameRendered = false
        // 新会话 = 新解码器 + 新的首帧等待：上一场留下的那个绑在上一块 Surface 上，
        // 留着它只会让「有没有解码器」这一格骗人。首帧兜底由 [VideoReceivePath] 按
        // **每一个解码器**重新武装（第二次连接等不到 IDR 就是黑屏，2026-12-05 第三次现场）。
        videoPath.release()
        // 声明支持光标通道（shape_id = 0 = 协商信号）：被控端收到后才停止把指针烘进视频，
        // 并回一条 session.start{cursor_baked=false}。不发这一条，被控端保持烘焙（老行为）。
        sess.requestCursorChannel()
        // 新会话：新的被控端还不知道我们在看哪一块，去重登记必须从零开始
        // （否则第一次上报会被判成"与上一份相同"而永远不发）。
        viewportReportGate.reset()
        // 首帧之后立刻上报一次：被控端据此按可视区定第一帧的编码分辨率（它此前只知道
        // --max-width 的静态上限，也就是改前"整屏降分辨率再放大"的那条路）。
        requestViewportReport()
        // 起步就要一颗 IDR（NYCD-157）：宿主自己的 GOP 最长 2s，2026-12-05 现场那颗关键帧
        // 比解码器起来晚 1.1 秒才发出——而这 1.1 秒只是"在等下一个 GOP"。要一颗比等 GOP 快。
        // 限频在 SessionClient 的 KeyframeResync 里：这一次算"第一次"，同一秒内解码闸门与
        // 首帧兜底再来要都属于合并，不会变成 IDR 风暴。
        sess.onDecoderWaitingForIdr()
        // Surface 的创建回调已在 buildSessionPane 里注册（转屏/回后台都可能重建它），
        // 这里只负责「现在就有一个可用 surface」的那条常见路径。
        val holder = videoSurface.holder
        if (holder.surface != null && holder.surface.isValid) {
            launchDecoder(holder.surface)
        }
    }

    /**
     * 把解码器接到 [surface] 上。
     *
     * 先关旧的再开新的：Surface 被系统重建时旧解码器绑的是已销毁的 Surface，
     * 不换掉的话画面会停在最后一帧（用户看到的是「转屏后画面冻结」，且不会自愈）。
     * 同一帧里重复调用是安全的：runOnUiThread 里先 close 再赋新值。
     */
    private fun launchDecoder(surface: android.view.Surface) {
        runOnUiThread {
            if (!connected) return@runOnUiThread
            // key 直接用 surface 对象本身：同一块 surface 稳定，系统重建后一定不同，
            // 且没有哈希碰撞风险。[VideoReceivePath] 只在「没有解码器」或「换了 surface」时
            // 真的造一个，并且负责让新解码器自己把画面顶起来。
            if (videoPath.onSurfaceReady(surface, SystemClock.elapsedRealtime())) {
                Log.i(TAG, "video decoder created for new surface")
            }
        }
    }

    /**
     * 造一个接到 [surface] 上的解码器（只在 [VideoReceivePath] 需要时被调）。
     *
     * 首帧回调只做两件事：让接收路径知道「这块解码器出过画面了」（首帧兜底随之停），
     * 再把 UI 上的 PARTIAL 撤掉。解码器自己的错误/尺寸/几何回调照旧。
     */
    private fun newVideoDecoder(
        surface: android.view.Surface,
        sets: ParameterSetCache.Sets?,
    ): VideoDecoder {
        // 新解码器 = 上一次的错误不再代表当前状态，先清掉再显示「已启动」。
        decoderErrorText = null
        return VideoDecoder(
            surface = surface,
            onFirstFrame = {
                runOnUiThread {
                    firstFrameRendered = true
                    val waited = videoPath.waitingSinceMs()
                    videoPath.onFirstFrame()
                    Log.i(
                        TAG,
                        "first_frame=ok waited_ms=" +
                            if (waited < 0) "-" else (SystemClock.elapsedRealtime() - waited).toString(),
                    )
                    videoPlaceholder.visibility = View.GONE
                    // 首帧上屏只说明**桌面画面**起来了。这一拍（videoDiagTick）还负责
                    // 摄像头/声音两路的实测帧率与「开着却没有数据」的兜底 —— 2026-12-09
                    // 之前这里把它一起 remove 了，于是每一场会话在首帧之后就不再有任何
                    // 媒体读数：声音永远是 0/s、摄像头永远不报「没有画面」，解码器失败
                    // 也没有人显示。症状就是用户报的「点了没声音、没画面，也没有任何提示」。
                    sessionMeta.text = (sessionMeta.text.toString() + " · 画面已上屏")
                }
            },
            onError = { msg ->
                runOnUiThread {
                    // 原文写进占位：用户念一句就能说清解码器为什么没起来，
                    // 比让他翻 logcat 快一个数量级。
                    decoderErrorText = msg
                    updateVideoPlaceholder()
                    showError("画面解码失败：$msg")
                }
            },
            // 真实尺寸由解码器从输出格式里取（含 crop），这里只负责喂给几何状态。
            onVideoSizeChanged = { size -> runOnUiThread { onRemoteVideoSize(size) } },
            // 闸门等 IDR 时主动向被控端要一个（限频在 SessionClient 的 KeyframeResync 里）：
            // 干等下一个 GOP 是 3 秒白卡，要一个通常几百毫秒就回来。
            onWaitingForIdr = { session?.onDecoderWaitingForIdr() },
            // 几何与帧同拍落地：解码线程在上屏前同步等主线程（见 onFrameAboutToPresent）。
            onBeforePresent = { onFrameAboutToPresent() },
            // 光标的时间对齐（schema_rev 26，§3.5）：这一帧上屏之后才轮到 pts <= 它的光标。
            onPresented = { ptsUs ->
                lastPresentedPtsUs = ptsUs
                if (cursorChannel.onFramePresented(ptsUs)) {
                    runOnUiThread { cursorOverlay.show(cursorChannel.placement()) }
                }
            },
            // 参数集在 configure 前交给解码器：新解码器不许依赖对端重发 CSD（COL-264）。
        ).withParameterSets(sets).also { it.start() }
    }

    /**
     * 远端画面尺寸变化：换分辨率、换被控端、被控端按可视区裁剪都走这里。
     *
     * 这里喂的是**解码器解出来的帧像素**，它是画面形状的唯一事实（见 [RemoteViewport.setFrameSize]）：
     * 桌面多大、裁了哪一块都可以从线上字段来，唯独"这一帧长什么样"不行。改前只在整帧时
     * 才更新宽高比，裁剪帧的形状只能靠 ack 声明 —— 2026-12-05 真机上 ack 把桌面报成
     * 主控端的渲染区尺寸，16:9 的帧被拉开（NYCD-149）。
     *
     * 保留缩放倍数（用户的缩放意图仍然有效），然后重排画面与输入面。
     */
    private fun onRemoteVideoSize(size: VideoSize) {
        if (remoteVideoSize == size) return
        remoteVideoSize = size
        viewport.setFrameSize(size.width, size.height)
        pinSurfaceBuffer()
        refreshGeometry()
    }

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
    private var surfaceBuffer: Pair<Int, Int>? = null

    private fun pinSurfaceBuffer() {
        val holder = videoSurface.holder
        if (holder.surface == null || !holder.surface.isValid) {
            // surface 还没建好：surfaceChanged 会再来一次（SurfaceHolder 的约定）。
            return
        }
        val size = remoteVideoSize
        if (size == null) {
            surfaceBuffer = null
            holder.setSizeFromLayout()
            return
        }
        val buffer = VideoGeometry.surfaceBufferSize(
            size.width, size.height, stage.width, stage.height,
        )
        surfaceBuffer = buffer
        holder.setFixedSize(buffer.first, buffer.second)
    }

    /**
     * 按当前几何重排视频 Surface：可见区域 = letterbox 后的内容矩形（黑边留在 stage 底色上）。
     *
     * 为什么不能继续用 MATCH_PARENT：那等于把画面拉伸填满控件，比例不对时人物会变形，
     * 而且一旦按内容矩形归一化落点，画面与落点又会各算一套。
     *
     * SurfaceView 的 buffer 会被 SurfaceFlinger **直接拉伸到这一层的大小**（它不认 buffer
     * 自己的宽高比），所以这里给出的矩形就是画面最终的形状 —— 宽高比算错一次，画面就变形一次。
     * 形状的口径只有 `RemoteViewport.fit`（最终由帧像素定，见 `VideoGeometry`）。唯一的
     * MATCH_PARENT 分支是 stage 还没有尺寸（`fit.isEmpty`）：那一刻什么都没显示，谈不上变形。
     *
     * 这里只改**图层矩形**；buffer 的几何由 [pinSurfaceBuffer] 钉在帧像素上 —— 两者分开
     * 之后，缩放/平移动的是"画多大"，不是"解码器往多大的缓冲里写"（2026-12-05 花屏的机制）。
     */
    private fun applyVideoGeometry() {
        // 验收 A/B 的旁路：关掉「手势期间本地变换」= L1 存在之前的行为。只由
        // DebugGestureProbe 的调试广播设置，release 构建里没有任何代码能打开它。
        if (gestureActive && DebugGestureProbe.localTransformOff) return
        val boxWidth = stage.width
        val boxHeight = stage.height
        if (boxWidth <= 0 || boxHeight <= 0) return
        val fit = viewport.fit(boxWidth.toDouble(), boxHeight.toDouble())
        // 光标层与视频面用**同一个** fit：两边各算一次就迟早对不上（而"指针偏一点"这种事
        // 只能靠肉眼发现）。桌面物理宽度 = 帧像素宽 ÷ 这一帧覆盖桌面的比例，用来把位图
        // （桌面像素口径）换算到控件像素。
        val framePx = remoteVideoSize
        val desktopPx = if (framePx != null && viewport.source.width > 0.0) {
            framePx.width / viewport.source.width
        } else {
            0.0
        }
        if (::cursorOverlay.isInitialized) {
            cursorChannel.onGeometry(fit, selectedDisplayId, cursorTransformVersion, desktopPx)
            cursorOverlay.show(cursorChannel.placement())
        }
        val current = videoSurface.layoutParams as? FrameLayout.LayoutParams ?: return
        if (fit.isEmpty) {
            if (current.width != ViewGroup.LayoutParams.MATCH_PARENT) {
                videoSurface.layoutParams = FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT
                )
            }
            return
        }
        val computed = RenderRect(
            left = fit.offsetX,
            top = fit.offsetY,
            width = fit.contentWidth,
            height = fit.contentHeight,
            letterboxed = false,
        )
        val applied = RenderRect(
            left = computed.left.roundToInt().toDouble(),
            top = computed.top.roundToInt().toDouble(),
            width = computed.width.roundToInt().toDouble(),
            height = computed.height.roundToInt().toDouble(),
            letterboxed = false,
        )
        // 运行期自查（NYCD-152）：三次修法都在改"哪个字段算形状"，却没有人检查**真正设到
        // SurfaceView 上的**矩形与这一帧的像素是不是同一件事 —— 于是"读数自洽、画面不全"
        // 连活三轮。这里三个数一起比：算出来的、交出去的、帧的像素。不成立就落一行
        // `video_geom_mismatch`，并按帧锁形之后的矩形上屏（不是静默接受错的）。
        val frame = remoteVideoSize
        val audit = VideoGeometry.audit(
            computed = computed,
            applied = applied,
            frameWidth = frame?.width,
            frameHeight = frame?.height,
            viewportWidth = boxWidth.toDouble(),
            viewportHeight = boxHeight.toDouble(),
            scale = viewport.scale,
            usedDesktopAspect = viewport.aspectRatio,
            ackDesktopAspect = viewport.declaredAspect,
            source = viewport.source,
        )
        lastGeomAudit = if (audit.ok) "ok" else audit.reason
        var rect = computed
        if (!audit.ok) {
            logGeomMismatch(audit)
            if (audit.reason == "aspect" || audit.reason == "override") {
                rect = VideoGeometry.frameLocked(computed, frame?.width, frame?.height)
            }
        } else {
            logGeomCropMismatch(audit)
        }
        val width = rect.width.roundToInt()
        val height = rect.height.roundToInt()
        val left = rect.left.roundToInt()
        val top = rect.top.roundToInt()
        // 缩放后内容可能大于控件：负 margin + 父容器裁剪，等于把放大的画面「探出」可视区。
        if (current.width == width && current.height == height &&
            current.leftMargin == left && current.topMargin == top
        ) {
            return
        }
        if (gestureActive) ++gestureLocalUpdates
        videoSurface.layoutParams = FrameLayout.LayoutParams(width, height).apply {
            leftMargin = left
            topMargin = top
        }
    }

    /// 上一行 `video_geom_mismatch` 的原文：只在变化时打，避免每帧刷屏（与 geometry= 同口径）。
    private var lastGeomMismatch: String = ""

    /// 最近一次自查的结论，进 `geometry=` 那一行（下一条现场读数不用再推理"护栏在不在"）。
    private var lastGeomAudit: String = ""

    /**
     * 自查不通过：矩形的形状/位置/尺寸与事实对不上。
     *
     * 调试与验收只认这一行 —— 它同时带上计算值、上交值、帧像素与视口，四个数一起才判得清
     * 是"算错了"还是"被谁覆盖了"（第三次复报的教训：分开看每一段都自洽）。
     */
    private fun logGeomMismatch(audit: VideoGeometry.GeomAudit) {
        val text = "video_geom_mismatch reason=${audit.reason} ${audit.detail} ${audit.cageDetail}"
        if (text == lastGeomMismatch) return
        lastGeomMismatch = text
        Log.w(TAG, text)
    }

    /**
     * 帧的像素形状与 ack 描述的那块桌面不一致（不是矩形的错，是上游两条消息对不上）。
     *
     * 现场（2026-12-05 第三次）：`画面 796×1080` 而 `裁剪 … 906×1080`，两者宽高比差 13.8% ——
     * 这行日志把"到底哪个数在撒谎"直接摆在宿主与解码器责任人面前。矩形已经按帧锁形
     * 上屏（见的 [logGeomMismatch] 之外的 [VideoGeometry.frameRect]），所以这里只记不改。
     */
    private fun logGeomCropMismatch(audit: VideoGeometry.GeomAudit) {
        if (!audit.cropMismatch) return
        val text = "video_geom_mismatch reason=frame_vs_crop ${audit.cageDetail} " +
            "frame=${remoteVideoSize?.width}x${remoteVideoSize?.height} " +
            "ack=${lastAckDesktop?.first}x${lastAckDesktop?.second} see=${lastAckText}"
        if (text == lastGeomMismatch) return
        lastGeomMismatch = text
        Log.w(TAG, text)
    }

    /**
     * 请求一次可视区上报（手势结束 / 转屏 / 窗口尺寸变化）。
     *
     * 触发点是布局 pass 与手势结束，但**只有几何真的变了才算一次**：布局 pass 也会由
     * 「某个控件重写了一遍文本」引起 —— 收 ack 后重写面板读数正是这样，于是每一轮 ack
     * 都会换回一条上报，形成 3.3Hz 自激（2026-12-02 实测，NYCD-105）。判据因此是
     * [ViewportReportGate] 的"这份几何是新的吗"，不是"布局跑了没有"。
     *
     * 真正发由 [scheduleViewportReport] 按防抖排期：拖动途中每帧发一次等于每帧换一次
     * 编码分辨率，每次一颗 IDR，画面只会更抖。
     */
    private fun requestViewportReport() {
        if (session == null) return
        val report = currentViewportReport() ?: return
        if (!viewportReportGate.accept(report)) {
            // 几何没变（轻点一下也会走到这里）：没有要等的东西，别把这一条取证窗口留着。
            resetSmoothnessWindow()
            return
        }
        scheduleViewportReport()
    }

    /**
     * 当前该报的那一份（含上报模式）。**两个调用点（去重与真发）必须走同一个函数**：
     * 分开算的话，去重比的是"整帧的报告"、真发的是"裁剪的报告"，于是模式一变就被去重掉 ——
     * 画面会永远停在裁剪档上（或反之，每条布局 pass 都重发一次）。
     */
    private fun currentViewportReport(): ViewportReport? {
        if (session == null) return null
        val now = SystemClock.uptimeMillis()
        val decision = CropPolicy.decide(idleSinceInteractionMs(now), session?.targets?.kbps ?: 0)
        applyViewportMode(decision)
        return viewport.report(stage.width.toDouble(), stage.height.toDouble(), decision.mode)
    }

    /** 距上一次用户动画面过了多久；从没动过时返回 Long.MAX_VALUE（= 一直是静止的）。 */
    private fun idleSinceInteractionMs(nowMs: Long): Long =
        if (lastInteractionMs <= 0L) Long.MAX_VALUE else (nowMs - lastInteractionMs).coerceAtLeast(0L)

    /**
     * 模式落定 + 变化时打一行 `viewport_mode`。不排上报 —— 触发上报的是几何事件与手势，
     * 在这里再排一次会让"计算读数"变成"产生上报"，那条 3.3Hz 自激（NYCD-105）正是这么来的。
     */
    private fun applyViewportMode(decision: CropPolicy.Decision) {
        if (decision.mode == viewportMode) {
            viewportModeReason = decision.reason
            return
        }
        if (decision.mode == ViewportMode.Full) {
            // 切回整帧：手上还只有旧的那一块，先冻住几何直到盖得住视口的一帧上屏。
            viewport.freezePanUntilCovered()
        }
        Log.i(
            TAG,
            "viewport_mode ${if (decision.cropped) "cropped" else "full"} reason=${decision.reason}" +
                " idle_ms=${idleSinceInteractionMs(SystemClock.uptimeMillis())}" +
                " target_kbps=${session?.targets?.kbps ?: 0}" +
                " scale=${fmt2(viewport.scale)} frozen=${viewport.isPanFrozen}",
        )
        viewportMode = decision.mode
        viewportModeReason = decision.reason
    }

    /** 用户开始动画面：静止计时归零、立刻回到整帧，并排一次上报把新窗口送出去。 */
    private fun onViewportInteraction() {
        lastInteractionMs = SystemClock.uptimeMillis()
        if (viewportMode == ViewportMode.Cropped) {
            applyViewportMode(CropPolicy.Decision(ViewportMode.Full, "interaction"))
            requestViewportReport()
        } else {
            viewportModeReason = "interaction"
        }
    }

    /**
     * 排一次上报。**不延迟**：所有触发点（手势结束 / 转屏 / 窗口尺寸 / 双击缩放 / 会话建立）
     * 都是离散事件，没有任何一条路径按帧调用它 —— 旧实现的尾沿防抖 300ms 于是变成纯延迟。
     * 同一帧内的重复触发由 [viewportReportRunnable] 去重（一个 runnable 在排队就不再排）。
     */
    private fun scheduleViewportReport() {
        if (viewportReportRunnable != null) return
        val runnable = Runnable {
            viewportReportRunnable = null
            emitViewport()
        }
        viewportReportRunnable = runnable
        viewportHandler.post(runnable)
    }

    /**
     * 真正发一条 session.viewport。
     *
     * 两个尺寸分开算，因为它们是两件事：
     *   * `left/top/width/height` 是**桌面归一**矩形（被控端据此裁剪）；
     *   * `device_px_*` 是这块可视区在本机设备上有多少像素（被控端据此决定输出多大，
     *     也是"1:1 直出"的判据）。4K 桌面的 1/4 宽是 960 桌面像素，1080p 桌面的 1/4 宽
     *     是 480 —— 只报比例，被控端就不知道该发多少像素。
     */
    private fun emitViewport() {
        val s = session ?: return
        // 发的时候重算一次：上报必须是**当前**几何（排期到执行之间可能又变过）。
        val report = currentViewportReport() ?: return
        // 主线程只负责「读几何 + 入队」；写 socket 的是 SessionClient 的写线程。
        // 发送失败（通道已坏）在这里接住并按断线收场，不让一条 IOException 崩在 UI 线程上。
        if (!sendControl("可视区上报") {
                s.sendViewport(
                    left = report.left,
                    top = report.top,
                    width = report.width,
                    height = report.height,
                    devicePxWidth = report.devicePxWidth,
                    devicePxHeight = report.devicePxHeight,
                    scale = report.scale,
                )
            }
        ) {
            // 没发出去就不算报过：撤销去重登记，否则下一次同样的几何会被当成"没变"而永远不发。
            viewportReportGate.reset()
            return
        }
        if (gestureReleaseMs >= 0 && gestureReportMs < 0) {
            gestureReportMs = SystemClock.uptimeMillis()
        }
        // 归一量按 0..1 打（与 2026-12-02 真机那份证据同一口径），wire 值本身是 0..10000。
        val norm = InputMapper.NORM_MAX.toDouble()
        Log.i(
            TAG,
            "viewport_out rect=${fmt4(report.left / norm)},${fmt4(report.top / norm)}" +
                " ${fmt4(report.width / norm)}x${fmt4(report.height / norm)}" +
                " device=${report.devicePxWidth}x${report.devicePxHeight}" +
                " scale=${fmt2(report.scale)}" +
                " mode=${if (report.cropped) "cropped" else "full"}" +
                " why=$viewportModeReason",
        )
    }

    /**
     * 收到 viewport_ack：**暂存**「下一帧覆盖桌面的哪一块」，等那一帧真的要上屏时再落地。
     *
     * 为什么不能在这里直接改 [RemoteViewport.source]：ack 与它描述的那一帧是两条消息，
     * 帧在后（要等它到达 + 解码）。中间这段窗口里，界面上还是**旧帧**，若先把 source 换成
     * 新矩形，旧帧就会被塞进新矩形里画 —— 放大 2x 时表现为「画面缩成半屏又跳回来」，
     * 也就是用户说的「卡一下再跳」。落地时机见 [onFrameAboutToPresent]。
     *
     * ack 只说明两件事：这一帧覆盖桌面的哪一块、桌面本身多大。**帧的像素尺寸不进几何** ——
     * 它只决定这一帧有多清晰，而画面摆多大由"这一帧覆盖桌面哪一块 × 用户的缩放倍数"决定。
     * 把它喂进 contain/1:1 会在裁剪回来那一刻改写用户的意图（2026-12-02 真机「放大 2x →
     * 双指平移 → 画面缩回 0.5x」，NYCD-102）。
     *
     * 帧的真实尺寸只来自解码器（[onRemoteVideoSize]）：被控端对 out_* 的任何说法都不能替代
     * 实际解开的那一帧，否则没有缩放后端的宿主会把整帧说成裁剪帧（NYCD-105）。
     *
     * 缩放倍数与平移一个字节都不动：它们表达的是用户意图，ack 只回答「帧覆盖哪一块」。
     */
    private fun onViewportAck(ack: ViewportAck) {
        runOnUiThread {
            lastAckText = ack.describe()
            lastAckDesktop = ack.sourceWidth to ack.sourceHeight
            if (gestureReleaseMs >= 0 && gestureAckMs < 0) {
                gestureAckMs = SystemClock.uptimeMillis()
            }
            // 只采纳两件事：这一帧覆盖桌面的哪一块、桌面本身多大。缩放倍数与平移是用户的
            // 意图，ack 不许碰 —— 以前这里会按 outWidth 把倍数拉到 1:1，而 outWidth 是
            // 被控端按（报小了的）设备像素降采样后的帧宽，于是每收一次 ack 画面就缩一档。
            // 整帧时 ack.source 是 FULL，落点自然回到整块桌面（退化路径也是这个语义）。
            // 但先**暂存**：见方法注释，几何必须和它描述的那一帧同拍落地。
            viewport.offerFrame(ack.source, ack.sourceWidth, ack.sourceHeight)
            if (viewport.hasOfferedFrame) {
                // 帧先到时的兜底：最多等 FRAME_OFFER_DEADLINE_MS 就按 ack 落地（见常量说明）。
                viewportHandler.postDelayed({ commitPendingFrameOnUi() }, FRAME_OFFER_DEADLINE_MS)
            }
            // `remoteVideoSize` 只由解码器报的**真实帧尺寸**写（[onRemoteVideoSize]）。
            // 这里以前会拿 ack 的 out_* 覆盖它，而 out_* 是被控端的一面之词：没有缩放后端时
            // 它报的是一个根本没发生的裁剪尺寸（NYCD-105）。画面几何的唯一事实只有解码出来
            // 的那一帧；ack 的 out_* 只配进日志（[lastAckText] 已经带了）。
            planner.reset()
            // 只刷读数，不动画面：几何要等与之配对的那一帧上屏（见 onFrameAboutToPresent）。
            refreshGeometry(relayout = false)
            Log.i(TAG, "viewport_ack crop=${ack.cropped} ${ack.describe()} scale=${fmt2(viewport.scale)}")
        }
    }

    /**
     * 解码线程在**每一帧上屏之前**调这里：把暂存的几何落地，再让这一帧上屏。
     *
     * 为什么必须同步（阻塞等主线程）：几何是 View 的布局，只有主线程能改；而顺序反过来
     * （先上屏后改布局）就会有一帧按旧矩形摆放新内容。这一跳只在几何真的变了时发生
     * （一次手势 0~2 次），阻塞上限 [FRAME_SYNC_TIMEOUT_MS]，超时就先上屏、下一帧再补 ——
     * 宁可差一帧，也不能把解码线程卡死。
     */
    private fun onFrameAboutToPresent() {
        if (viewport.hasOfferedFrame) {
            val latch = java.util.concurrent.CountDownLatch(1)
            viewportHandler.post {
                try {
                    commitPendingFrameOnUi()
                } finally {
                    latch.countDown()
                }
            }
            try {
                latch.await(FRAME_SYNC_TIMEOUT_MS, java.util.concurrent.TimeUnit.MILLISECONDS)
            } catch (_: InterruptedException) {
                Thread.currentThread().interrupt()
            }
            return
        }
        // 几何没变（ack 的 Static 分支，或这一帧在 ack 之前就解完了）：只记「首帧到了」。
        if (gestureReleaseMs >= 0 && gestureAckMs >= 0 && gestureFirstFrameMs < 0) {
            gestureFirstFrameMs = SystemClock.uptimeMillis()
            runOnUiThread { logSmoothness() }
        }
    }

    /**
     * 把暂存的几何落地（UI 线程）。**幂等**：帧钩子与截止兜底都会调，谁先到谁生效。
     */
    private fun commitPendingFrameOnUi() {
        if (!viewport.commitOfferedFrame()) return
        refreshGeometry()
        if (gestureReleaseMs >= 0 && gestureFirstFrameMs < 0) {
            gestureFirstFrameMs = SystemClock.uptimeMillis()
            logSmoothness()
        }
    }

    /**
     * 一条手势的流畅性取证：`smooth_out role=... release→report/ack/frame local_frames=...`。
     *
     * 三个时间都以**松手那一刻**为 0 点，单位 ms；`local_frames` 是手势期间本地画面真的
     * 重排了几次（L1 在不在跟手的直接证据）。一行一条手势，不刷屏。
     */
    private fun logSmoothness() {
        val release = gestureReleaseMs
        if (release < 0) return
        val report = if (gestureReportMs >= 0) gestureReportMs - release else -1L
        val ack = if (gestureAckMs >= 0) gestureAckMs - release else -1L
        val frame = if (gestureFirstFrameMs >= 0) gestureFirstFrameMs - release else -1L
        val span = if (gestureStartMs > 0 && release > gestureStartMs) release - gestureStartMs else 0L
        val fps = if (span > 0) gestureUiFrames * 1000.0 / span else 0.0
        Log.i(
            TAG,
            "smooth_out role=$gestureRole release_to_report_ms=$report release_to_ack_ms=$ack" +
                " release_to_frame_ms=$frame local_frames=$gestureLocalUpdates" +
                " gesture_ms=$span ui_frames=$gestureUiFrames ui_fps=${String.format(Locale.US, "%.1f", fps)}" +
                " scale=${fmt2(viewport.scale)}",
        )
        gestureReleaseMs = -1L
        gestureReportMs = -1L
        gestureAckMs = -1L
        gestureFirstFrameMs = -1L
        gestureRole = "none"
        gestureLocalUpdates = 0
    }

    private fun fmt4(value: Double): String = String.format(Locale.US, "%.4f", value)
    private fun fmt2(value: Double): String = String.format(Locale.US, "%.2f", value)

    /** 屏上每个 dp 多少像素：手势的手感参数（24dp 橡皮筋、600dp/s 边缘平移）都是 dp 口径。 */
    private val density: Float get() = resources.displayMetrics.density

    /** 一键回 1x 并居中（胶囊的点击目标）。 */
    private fun resetZoomToFit() {
        noteLocalTransform("reset")
        viewport.reset()
        planner.reset()
        refreshGeometry()
        finishGesture()
        requestViewportReport()
        Log.i("NYCDESK", "gesture_out=zoom_reset")
    }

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
    private val edgePanRunnable = object : Runnable {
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
     * 指尖 (x, y)（输入面像素）处的边缘推力：不在带子里、非鼠标模式、或还没放大到可平移时为零推力。
     *
     * 单指拖动与逐帧驱动共用这一份口径，否则「手指动了」和「手指按住」两条路会算出不同的推力。
     */
    private fun edgePushAt(x: Float, y: Float): EdgeAutoPan.Push {
        if (!viewport.isPannable) {
            return EdgeAutoPan.Push()
        }
        // 按**可见区**（内容 ∩ 控件）算，而不是整个控件：1x 时上下是黑边，
        // 手指在黑边里推不该让画面动；放大后内容顶到屏幕边上，那边就是可见区的边。
        val fit = viewport.fit(stage.width.toDouble(), stage.height.toDouble())
        return EdgeAutoPan.pushIn(
            x, y,
            EdgeAutoPan.visibleBox(
                stage.width.toFloat(), stage.height.toFloat(),
                fit.offsetX.toFloat(), fit.offsetY.toFloat(),
                fit.contentWidth.toFloat(), fit.contentHeight.toFloat(),
            ),
        )
    }

    /** 绝对语义下把远端光标重新落到指尖（几何变化后调用）。 */
    private fun followCursorToFinger() {
        if (inputMode != PointerMotionPlanner.Mode.Absolute) return
        val pad = inputPad ?: return
        val fit = viewport.fit(pad.width.toDouble(), pad.height.toDouble())
        val point = planner.absolutePosition(fit, lastTrackX, lastTrackY) ?: return
        lastPoint = point
        sendAbsolute(point)
    }

    private fun scheduleEdgePan() {
        if (edgePanScheduled) return
        edgePanScheduled = true
        stage.postOnAnimation(edgePanRunnable)
    }

    /// `pan=(x,y)` 读数：诊断日志里凡是要证明「画面到底挪没挪」都靠它。
    private fun fmtPan(): String = String.format(
        Locale.US, "%.0f,%.0f", viewport.panOffsetX, viewport.panOffsetY,
    )

    /**
     * 边缘跟随的逐帧证据（诊断开时才打）。
     *
     * 一行里放齐裁决所需的全部数字：推力（方向与深度）、指尖位置、可见区、两轴余量、
     * 本帧位移与「几何到底动了没有」、以及此刻远端光标的归一化落点。
     * 少任何一项，都会出现「推不动」说不清是没余量、方向反了、还是循环停了的情况。
     */
    private fun logEdgePan(dx: Float, dy: Float, moved: Boolean) {
        val w = stage.width.toDouble()
        val h = stage.height.toDouble()
        val (slackX, slackY) = viewport.panSlack(w, h)
        val fit = viewport.fit(w, h)
        val box = EdgeAutoPan.visibleBox(
            w.toFloat(), h.toFloat(),
            fit.offsetX.toFloat(), fit.offsetY.toFloat(),
            fit.contentWidth.toFloat(), fit.contentHeight.toFloat(),
        )
        val cursor = lastPoint
        Log.i(
            "NYCDESK",
            String.format(
                Locale.US,
                "edge_pan push=%.2f,%.2f finger=%.0f,%.0f box=%.0f,%.0f %.0fx%.0f " +
                    "pan=%s slack=%.0f,%.0f step=%.1f,%.1f moved=%b cur=%d,%d scale=%.2f",
                edgePanPush.x, edgePanPush.y, lastTrackX, lastTrackY,
                box.left, box.top, box.width, box.height,
                fmtPan(), slackX, slackY, dx, dy, moved,
                cursor.x, cursor.y, viewport.scale,
            ),
        )
    }

    /**
     * 橡皮筋回弹：松手/到边之后把显示位移收回去（约 150ms）。
     *
     * 每帧收 35%：0.65^9 ≈ 0.02，9 帧（≈150ms）就看不见了；一口气归零会显得「咯噔」一下。
     */
    private val overscrollRunnable = object : Runnable {
        override fun run() {
            overscrollScheduled = false
            val more = viewport.settleOverscroll(OVERSCROLL_SETTLE_STEP)
            refreshGeometry()
            if (more) scheduleOverscrollSettle()
        }
    }

    private fun scheduleOverscrollSettle() {
        if (overscrollScheduled) return
        overscrollScheduled = true
        stage.postOnAnimation(overscrollRunnable)
    }

    /** 当前屏幕方向（只区分两极：锁定与重排都只需要这个）。 */
    private fun currentDirection(): ScreenDirection =
        if (resources.configuration.orientation == Configuration.ORIENTATION_LANDSCAPE) {
            ScreenDirection.LANDSCAPE
        } else {
            ScreenDirection.PORTRAIT
        }

    private fun rotateOrientation() = applyOrientation(orientationState.rotate())

    private fun toggleOrientationLock() = applyOrientation(orientationState.toggleLock())

    /**
     * 方向的两行读数（抽屉里「旋转方向」与「锁定方向」）。
     *
     * 为什么要在这里刷：`onConfigurationChanged` 只在**真的转了**的时候来；用户点了而系统
     * 因故没转（例如已经在这一极），读数也必须立刻反映他按到了什么。
     */
    private fun refreshOrientationLabels() {
        refreshSettings()
        setDockRowValue(SessionDock.ROW_ROTATE, orientationState.rotateLabel)
        setDockRowContentDescription(
            SessionDock.ROW_ROTATE,
            "旋转屏幕方向（自动 → 横屏 → 竖屏 循环，当前 " +
                orientationState.choice.label + "）",
        )
        setDockRowValue(SessionDock.ROW_LOCK, orientationState.lockLabel(currentDirection()))
        setDockRowContentDescription(
            SessionDock.ROW_LOCK,
            if (orientationState.locked) {
                "当前方向已锁定，点一下解锁（回到 " + orientationState.choice.label + "）"
            } else {
                "锁定当前屏幕方向"
            },
        )
    }

    /**
     * 落定方向偏好：按钮文案 + 把期望方向交给系统。刻意不落盘（COL-247）。
     *
     * 为什么文案要在这里刷：`onConfigurationChanged` 只在**真的转了**的时候来；
     * 用户按了按钮而系统因故没转（例如已经在这一极），按钮也必须立刻反映他按到了什么。
     */
    private fun applyOrientation(state: OrientationState) {
        orientationState = state
        // 用户自己按出来的规则永远压过启动那一下的竖屏扳正（见 [snapLaunchToPortrait]）。
        launchSnapPending = false
        refreshOrientationLabels()
        requestedOrientation = activityInfoOrientation(state.requested(currentDirection()))
        Log.i(
            "NYCDESK",
            "orientation choice=" + state.choice + " locked=" + state.locked +
                " requested=" + requestedOrientation,
        )
    }

    /** 冷启动那一刻把上一次留下的横屏扳回竖屏；只扳一次，落地后由 [releaseLaunchSnap] 交回系统。 */
    private fun snapLaunchToPortrait() {
        val requested = OrientationState.launchRequest(currentDirection())
        if (requested == RequestedOrientation.UNSPECIFIED) return
        launchSnapPending = true
        requestedOrientation = activityInfoOrientation(requested)
        Log.i("NYCDESK", "launch_snap=portrait requested=" + requestedOrientation)
    }

    /**
     * 撤销启动那一下的竖屏请求，把方向规则交回 [orientationState]（冷启动是「自动」）。
     *
     * 为什么不一直接在 onCreate 里请求 PORTRAIT 了事：那就是「一刀锁死」，会话中把手机横过来
     * 再也不会转 —— 横屏看远程桌面是用户明确要的体验（COL-247）。所以只保住「启动进主界面这一下」。
     */
    private fun releaseLaunchSnap(newConfig: Configuration) {
        if (!launchSnapPending) return
        if (newConfig.orientation != Configuration.ORIENTATION_PORTRAIT) return
        launchSnapPending = false
        requestedOrientation =
            activityInfoOrientation(orientationState.requested(ScreenDirection.PORTRAIT))
        Log.i("NYCDESK", "launch_snap_released requested=" + requestedOrientation)
    }

    /** 期望方向 → `ActivityInfo` 常量。放这一层是因为 [OrientationState] 是零 `android.*` 的纯状态机。 */
    private fun activityInfoOrientation(requested: RequestedOrientation): Int = when (requested) {
        RequestedOrientation.UNSPECIFIED -> ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED
        RequestedOrientation.LANDSCAPE -> ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE
        RequestedOrientation.PORTRAIT -> ActivityInfo.SCREEN_ORIENTATION_PORTRAIT
    }

    /** 手势诊断叠加层开关：状态只在输入面上（它是唯一知道判定结果的地方）。 */
    /** 持久化的滚轮灵敏度；丢失/损坏时回到默认（配置坏了不该让 App 起不来）。 */
    private fun loadWheelSensitivity(): Float = getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
        .getFloat(KEY_WHEEL_SENSITIVITY, TouchGestureTracker.DEFAULT_WHEEL_SENSITIVITY)

    private fun setWheelSensitivity(value: Float, persist: Boolean = true) {
        wheelSensitivity = value.coerceIn(
            TouchGestureTracker.MIN_WHEEL_SENSITIVITY,
            TouchGestureTracker.MAX_WHEEL_SENSITIVITY,
        )
        inputPad?.wheelSensitivity = wheelSensitivity
        if (::sensitivityLabel.isInitialized) {
            sensitivityLabel.text = String.format(Locale.US, "灵敏度 %.2f×", wheelSensitivity)
        }
        if (::sensitivityBar.isInitialized) {
            val progress = ((wheelSensitivity - TouchGestureTracker.MIN_WHEEL_SENSITIVITY) *
                SENSITIVITY_STEPS_PER_UNIT).toInt()
            if (sensitivityBar.progress != progress) sensitivityBar.progress = progress
        }
        refreshSettings()
        if (persist) {
            getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
                .putFloat(KEY_WHEEL_SENSITIVITY, wheelSensitivity)
                .apply()
            Log.i("NYCDESK", "wheel_sensitivity=${String.format(Locale.US, "%.2f", wheelSensitivity)}")
        }
    }

    /** 「更多」面板展开/收起；展开后要重摆工具条（它变高了，贴底时会跑出屏幕）。 */


    /** 「100%」：1 远端像素对 1 设备像素（不是 1.0x 的 contain 比例）。 */
    private fun zoomToActualSize() {
        val target = viewport.scaleForActualSize(stage.width.toDouble(), stage.height.toDouble())
        if (target == null) {
            Log.i("NYCDESK", "zoom_actual=skipped reason=unknown_remote_size")
            return
        }
        applyAbsoluteScale(target, "actual")
    }

    /** 「＋ / −」：以画面中心为锚按档放大缩小。 */
    private fun zoomStep(factor: Double) {
        applyAbsoluteScale(viewport.scale * factor, "step")
    }

    /**
     * 把倍数设成绝对值：换算成 applyPinch 需要的相对倍数，锚点取画面中心。
     *
     * 为什么不直接改 [RemoteViewport.scale]：那个字段是 private set，而且改倍数必须同时
     * 处理锚点与平移夹取——绕过去就会出现「按 ＋ 画面往左上跑」。
     */
    private fun applyAbsoluteScale(target: Double, reason: String) {
        val w = stage.width.toDouble()
        val h = stage.height.toDouble()
        if (w <= 0.0 || h <= 0.0 || viewport.scale <= 0.0) return
        val factor = target / viewport.scale
        if (factor == 1.0) {
            Log.i("NYCDESK", "zoom_$reason=unchanged scale=${String.format(Locale.US, "%.2f", viewport.scale)}")
            return
        }
        onViewportInteraction()
        viewport.applyPinch(w, h, w / 2.0, h / 2.0, factor)
        planner.reset()
        refreshGeometry()
        requestViewportReport()
        Log.i(
            "NYCDESK",
            "gesture_out=zoom_set reason=$reason scale=${String.format(Locale.US, "%.2f", viewport.scale)}",
        )
    }

    /**
     * 重排画面 + 刷新几何读数（帧尺寸与缩放倍数）。
     *
     * [relayout] = false：只刷读数、不动画面。ack 到达时用它 —— 那一刻与之配对的帧
     * 还没上屏，把几何先摆上去就是「卡一下再跳」（见 [onViewportAck]）。
     */
    private fun refreshGeometry(relayout: Boolean = true) {
        if (relayout) applyVideoGeometry()
        inputPad?.invalidate()
        val size = remoteVideoSize?.let { "${it.width}×${it.height}" } ?: "未知（按 16:9 摆放）"
        val render = renderSummary()
        // 面板直接给出「被控端实际裁了哪一块、输出多大、为什么」：用户据此分得清
        // "裁剪生效了（Native）"与"被带宽降了（Bandwidth）"，否则两者都只表现为"有点糊"。
        // 末尾那段是**这一帧画成什么样**（渲染矩形 + 等比与否）：用户口述一句「绘 908×551 等比」
        // 就够定位「是不是被拉变形」，不必再猜是画面、落点还是面板的问题（NYCD-149）。
        // 倍率两位小数：一位小数会把连续变化的 1.51/1.53/1.55 全写成 1.5x/1.5x/1.6x ——
        // 「缩放像固定档位」这个抱怨有一半来自读数本身（2026-12-05 第三次现场）。
        geometryLabel.text = String.format(
            Locale.US, "画面 %s · 缩放 %.2fx%s · %s%s", size, viewport.scale,
            if (viewport.isPanned) " · 已偏移" else "", lastAckText,
            if (render.isEmpty()) "" else " · $render",
        )
        // 倍率读数落在底栏「画面」槽上：.2f 才看得见 1.00x 与 1.40x 的差别（.1f 会把 1.004
        // 显示成 1.0x，而那种「看不见的放大」正是 2026-11-28 双指拖不动事件的放大器）。
        updateDockStates()
        // 双指拖动走哪条路由只由一条派生：**放大到有得挪了吗**。每帧重算，
        // 因为用户在双击缩放的同一瞬间也可能正在双指拖动。
        inputPad?.panMode = viewport.isPannable
        inputPad?.wheelSensitivity = wheelSensitivity
        updatePointerGain()
        // 几何是输入路由的判据之一（双指拖动是平移还是滚页面）。真机上
        // 面板上看不到这行字时，logcat 里必须有据可查，否则「为什么不发滚轮包」只能靠猜。
        // 四组数必须**同时**出现在一行里（2026-12-05 两条现场读数都卡在"算出来的矩形"
        // 与"实际设置的尺寸"分不开）：帧像素（形状事实）、视口（contain 的盒子）、
        // 算出来的绘制矩形、真正落到 SurfaceView 上的尺寸与缓冲尺寸。
        val fit = if (stage.width > 0 && stage.height > 0) {
            viewport.fit(stage.width.toDouble(), stage.height.toDouble())
        } else {
            null
        }
        val frame = remoteVideoSize?.let { "${it.width}x${it.height}" } ?: "-"
        val draw = fit?.let {
            "${it.contentWidth.roundToInt()}x${it.contentHeight.roundToInt()}" +
                "@${it.offsetX.roundToInt()},${it.offsetY.roundToInt()}"
        } ?: "-"
        val lp = videoSurface.layoutParams as? FrameLayout.LayoutParams
        val surface = if (lp == null) {
            "${videoSurface.width}x${videoSurface.height}"
        } else {
            "${lp.width}x${lp.height}@${lp.leftMargin},${lp.topMargin}"
        }
        val buffer = surfaceBuffer?.let { "${it.first}x${it.second}" } ?: "跟随视图"
        val text = String.format(
            Locale.US,
            "%s|frame=%s|view=%dx%d|draw=%s|surface=%s|buf=%s|pan=%.0f,%.0f|rubber=%.0f,%.0f" +
                "|desktop=%.4f|audit=%s",
            geometryLabel.text, frame, stage.width, stage.height, draw, surface, buffer,
            viewport.panOffsetX, viewport.panOffsetY,
            viewport.overscrollDisplayX, viewport.overscrollDisplayY,
            viewport.aspectRatio, if (lastGeomAudit.isEmpty()) "-" else lastGeomAudit,
        )
        if (text != loggedGeometry) {
            loggedGeometry = text
            // 打的是 text 而不是 geometryLabel.text：pan/rubber 只在这一行里，
            // 少了它「画面到底挪没挪」在日志上就只剩一句「已偏移」。
            Log.i("NYCDESK", "geometry=$text gain=${planner.gain}")
        }
    }

    /// 上一次打进日志的几何读数（只在变化时打，避免每帧刷屏）。
    private var loggedGeometry: String = ""

    /** 读数里「这一帧画成什么样」那一段：把当前几何交给 [renderSummaryText] 拼。 */
    private fun renderSummary(): String {
        val boxWidth = stage.width.toDouble()
        val boxHeight = stage.height.toDouble()
        if (boxWidth <= 0.0 || boxHeight <= 0.0) return ""
        val fit = viewport.fit(boxWidth, boxHeight)
        val ack = lastAckDesktop
        return renderSummaryText(
            fit = fit,
            viewportWidth = boxWidth,
            viewportHeight = boxHeight,
            frameWidth = remoteVideoSize?.width,
            frameHeight = remoteVideoSize?.height,
            ackDesktopWidth = ack?.first,
            ackDesktopHeight = ack?.second,
            // 对照值取**帧**反推的桌面宽度，不取 `remoteWidth`：后者现在就是 ack 的声明，
            // 拿它跟 ack 比永远相等，这段诊断（现场 `ack桌面 908×932 ≠ 1216`）会变成哑的。
            derivedDesktopWidth = remoteVideoSize?.let {
                VideoGeometry.desktopWidth(it.width, viewport.source)
            },
            sourceIsFull = viewport.source.isFull,
        )
    }

    /** 当前会话的 SRP 状态（null 表示未握手/无需握手）。 */
    private fun sig0SrpState(): Boolean? = session?.srpAuthenticated

    private fun enterSimulatedSession(host: String, port: Int) {
        connected = true
        enterSessionUi()
        sessionMeta.text = "$host:$port · 界面预览（模拟，未建立连接）· TLS 未协商 · pin 未校验"
        videoPlaceholder.text = "模拟画面占位（未建立真实连接）"
        coordReadout.text = "坐标：—  ·  模拟预览（未发包）"
        renderState()
    }

    /** 最近一次由被控端回报的服务状态说明（仅用于对话框，不进状态机）。 */
    private var remoteServiceReason: String = ""

    /**
     * 解锁入口：只有被控端确实锁着才允许走到这里；口令输入框一次性使用、不回填。
     *
     * 输入类型用 TYPE_CLASS_TEXT|TYPE_TEXT_VARIATION_PASSWORD：Windows 账户口令可能含字母
     * 与符号，用数字键盘等于把一部分用户挡在门外；同时关掉自动纠错与建议（它们会把口令
     * 写进输入法的候选/学习库 —— 那等于把口令落盘到第三方应用里）。
     */
    private fun onUnlockTapped() {
        // 先看服务：已知停着的时候直接指路「开启服务」，比让用户输完口令再收到
        // UNLOCK_DISABLED 少一次往返，也少一次毫无意义的凭据输入。
        if (remoteUnlock.serviceRunning == false) {
            showError("远程解锁服务已停止：先点「解锁服务」开启，再回来解锁")
            return
        }
        if (!remoteUnlock.canAttempt) {
            showError(remoteUnlock.blockedReason() ?: "当前不能解锁")
            return
        }
        // 功能 1：记住过密码就直接发送，不再弹输入框（用户点名的「点解锁即自动解锁」）。
        // 记忆不可用（从未保存/密钥失效/开关关着）才走一次性输入。
        val remembered = unlockSecrets.recall()
        if (remembered != null) {
            note("解锁：使用记住的密码")
            sendUnlockAttempt(remembered)
            return
        }
        val input = EditText(this).apply {
            inputType = 0x00000081 // TYPE_CLASS_TEXT | TYPE_TEXT_VARIATION_PASSWORD
            isSingleLine = true
            hint = "Windows 登录口令"
            setImeOptions(android.view.inputmethod.EditorInfo.IME_ACTION_DONE)
            // 关掉纠错/建议：口令不应进入输入法的学习库。
            isSelected = false
            importantForAutofill = View.IMPORTANT_FOR_AUTOFILL_NO_EXCLUDE_DESCENDANTS
        }
        AlertDialog.Builder(this)
            .setTitle("远程解锁被控端")
            .setMessage(
                "将把下面这次输入的口令发送到被控端，由它在本机锁屏界面上输入（全程 TLS + pin，不落盘、不记录）。" +
                    "剩余 ${remoteUnlock.attemptsLeft} 次尝试；若始终不成功，请在被控端本机键盘上解锁。",
            )
            .setView(input)
            .setNegativeButton("取消", null)
            .setPositiveButton("解锁") { _, _ ->
                val password = input.text.toString()
                input.setText("")
                if (password.isEmpty()) {
                    showError("口令为空")
                    return@setPositiveButton
                }
                sendUnlockAttempt(password)
            }
            .show()
    }

    private fun sendUnlockAttempt(password: String) {
        val s = session
        if (s == null) {
            showError("尚未连接，无法解锁")
            return
        }
        val seq = remoteUnlock.beginAttempt(password) ?: run {
            showError(remoteUnlock.blockedReason() ?: "当前不能解锁")
            return
        }
        remoteUnlock.noteAttemptSent(seq)
        pendingUnlockPassword = password
        applyUnlockUi()
        scheduleUnlockTimeout(seq)
        inputExecutor.execute {
            try {
                s.requestUnlock(seq, password)
            } catch (e: Exception) {
                runOnUiThread {
                    // 异常消息里可能带请求内容：只取类型名，不回显 message。
                    if (remoteUnlock.onSendFailed(seq, e.javaClass.simpleName)) {
                        pendingUnlockPassword = null
                        showError(remoteUnlock.lastMessage ?: "发送失败")
                        applyUnlockUi()
                    }
                }
            }
        }
    }

    private fun scheduleUnlockTimeout(seq: Long) {
        // 比被控端自己的预算宽：宿主给助手 30s（含输入与 WTS 判定），这里再留 5s 余量。
        stage.postDelayed({
            if (remoteUnlock.onTimeout(seq)) {
                pendingUnlockPassword = null
                showError(remoteUnlock.lastMessage ?: "解锁超时")
                applyUnlockUi()
            }
        }, UNLOCK_TIMEOUT_MS)
    }

    /**
     * 服务开关：先问真值，再让用户选「开启/停止」。
     *
     * 为什么不做一个直接取反的开关：真值可能是「未知」（还没查过 / 服务没装），取反在没有
     * 真值的时候只是猜。先查一次、再让人选，代价是一次额外往返，换来的是界面上永远显示
     * 实际状态。
     */
    private fun onUnlockServiceTapped() {
        val s = session
        if (s == null) {
            showError("尚未连接，无法查询解锁服务")
            return
        }
        if (remoteUnlock.serviceRunning == null) {
            requestUnlockServiceState()
            return
        }
        val running = remoteUnlock.serviceRunning == true
        val detail = if (remoteUnlock.serviceReason.isNotEmpty()) {
            "\n\n被控端：${remoteUnlock.serviceReason}"
        } else {
            ""
        }
        AlertDialog.Builder(this)
            .setTitle("远程解锁服务")
            .setMessage("当前状态：${remoteUnlock.serviceLabel().removePrefix("解锁服务：")}$detail")
            .setPositiveButton(if (running) "停止" else "开启") { _, _ ->
                setUnlockService(enabled = !running)
            }
            .setNeutralButton("刷新状态", { _, _ -> requestUnlockServiceState() })
            .setNegativeButton("取消", null)
            .show()
    }

    private fun requestUnlockServiceState() {
        val s = session ?: return
        val seq = remoteUnlock.beginServiceQuery()
        applyUnlockUi()
        scheduleServiceTimeout(seq)
        inputExecutor.execute {
            try {
                s.requestUnlockService(seq)
            } catch (e: Exception) {
                runOnUiThread {
                    if (remoteUnlock.onServiceSendFailed(e.javaClass.simpleName)) applyUnlockUi()
                }
            }
        }
    }

    private fun setUnlockService(enabled: Boolean) {
        val s = session ?: return
        val seq = remoteUnlock.beginServiceSet()
        applyUnlockUi()
        scheduleServiceTimeout(seq)
        inputExecutor.execute {
            try {
                s.setUnlockService(seq, enabled)
            } catch (e: Exception) {
                runOnUiThread {
                    if (remoteUnlock.onServiceSendFailed(e.javaClass.simpleName)) applyUnlockUi()
                }
            }
        }
    }

    private fun scheduleServiceTimeout(seq: Long) {
        // 启停要等 SCM 真的换状态（最长 10s），超时给到 12s；回包与超时都只改这一颗按钮。
        stage.postDelayed({
            if (remoteUnlock.onServiceTimeout(seq)) applyUnlockUi()
        }, SERVICE_TIMEOUT_MS)
    }

    /**
     * 锁屏按钮：先二次确认，确认之后才发请求。
     *
     * 为什么必须二次确认：这一步点下去就回不去了 —— 被控端锁上之后，登录界面在 Winlogon
     * 安全桌面上，远端既截不到画面也注不进输入，**只能有人在本机键盘上解锁**。
     * 误触的代价是「对方机器在你回来之前一直是锁的」，比多一次点击贵得多。
     */
    private fun onLockScreenTapped() {
        if (remoteControl.lockTap() != RemoteControlState.LockTap.NeedsConfirm) return
        val s = session
        if (s == null) {
            showError("尚未连接，无法请求远端锁屏")
            return
        }
        AlertDialog.Builder(this)
            .setTitle("锁屏远端？")
            .setMessage(
                """
                远端会立刻锁屏：画面变黑、输入失效。

                解锁只能在被控端的本机键盘上做 —— 远程没有解锁通道（登录界面在系统安全桌面上）。
                确认对方机器就在手边，再继续。
                """.trimIndent(),
            )
            .setNegativeButton("取消", null)
            .setPositiveButton("锁屏") { _, _ -> sendLockScreenRequest(s) }
            .show()
    }

    private fun sendLockScreenRequest(s: SessionClient) {
        if (session !== s) return
        // 序号由状态机分配：同一时刻只允许一个在途请求，否则两条 ack 会先后改写同一个状态。
        val seq = remoteControl.confirmLock() ?: return
        applyRemoteControlUi()
        scheduleRemoteControlTimeout(seq)
        inputExecutor.execute {
            try {
                s.requestLockScreen(seq)
            } catch (e: Exception) {
                runOnUiThread {
                    remoteControl.onSendFailed(seq, e.message ?: e.javaClass.simpleName)
                    applyRemoteControlUi()
                }
            }
        }
    }

    /** 隐私屏开关：开关类操作不需要二次确认，点一下切一次。 */
    private fun onPrivacyScreenTapped() {
        val s = session
        if (s == null) {
            showError("尚未连接，无法切换远端隐私屏")
            return
        }
        val request = remoteControl.privacyTap() ?: return
        applyRemoteControlUi()
        scheduleRemoteControlTimeout(request.seq)
        inputExecutor.execute {
            try {
                s.setPrivacyScreen(request.seq, request.enabled)
            } catch (e: Exception) {
                runOnUiThread {
                    remoteControl.onSendFailed(request.seq, e.message ?: e.javaClass.simpleName)
                    applyRemoteControlUi()
                }
            }
        }
    }

    /**
     * ack 没有按时回来。
     *
     * 3s 是「一个局域网往返都嫌多」的量级：超时的处置与失败不同 —— 失败说明远端收到了
     * 并且拒绝了，超时更可能是**远端版本太旧**（还把这条消息当未知内容）或链路断了。
     * 两种情况的下一步完全不同，所以提示语也必须不同。
     */
    private fun scheduleRemoteControlTimeout(seq: Long) {
        stage.postDelayed({
            if (remoteControl.onTimeout(seq)) applyRemoteControlUi()
        }, RemoteControlState.CONTROL_TIMEOUT_MS)
    }

    private fun handleControlAck(ack: SessionControlAck) {
        when (ack) {
            is SessionControlAck.LockScreen -> remoteControl.onLockAck(
                seq = ack.seq,
                ok = ack.ok,
                errorCode = ack.errorCode,
                message = ack.message,
                lockError = ack.lockError,
            )
            is SessionControlAck.PrivacyScreen -> remoteControl.onPrivacyAck(
                seq = ack.seq,
                ok = ack.ok,
                enabled = ack.enabled,
                captureExcluded = ack.captureExcluded,
                errorCode = ack.errorCode,
                message = ack.message,
            )
            is SessionControlAck.Unlock -> onUnlockAck(ack)
        }
        applyRemoteControlUi()
    }

    /**
     * 解锁结论：成功才写回 Keystore，口令被拒就清掉记忆。
     *
     * 单独一层是为了让 [handleControlAck] 保持「一条 ack 一个分支」的浅结构；
     * 这里的每条规则（不重开对话框、失败清记忆）都只在这一处生效。
     */
    private fun onUnlockAck(ack: SessionControlAck.Unlock) {
        val attemptedPassword = pendingUnlockPassword
        if (remoteUnlock.onAck(ack.seq, ack.ok, ack.errorCode, ack.message)) {
            pendingUnlockPassword = null
            // 口令的结论只在这里显示一次；**不重开对话框**，用户要再试必须自己再点
            // 一次入口（避免手滑连点把三次机会用完）。
            if (ack.ok) {
                val remembered = attemptedPassword != null && unlockSecrets.remember(attemptedPassword)
                val message = remoteUnlock.lastMessage ?: "已在被控端完成解锁"
                showError(
                    if (remembered) message
                    else message + "（密码未记住：设备加密不可用或开关已关闭）",
                )
                // 解锁成功之后立刻向服务问一次真值：会话已解锁，开关的 available
                // 会从「无交互会话」翻成可用，界面不该等到下一次会话才更新。
                requestUnlockServiceState()
            } else {
                // 口令被拒 = 这段记忆大概率已经过期（用户改过 Windows 密码）。
                // 继续拿它自动重试只会消耗账户锁定机会，所以立刻清掉。
                if (ack.errorCode == RemoteUnlockState.ERROR_WRONG_PASSWORD) unlockSecrets.clear()
                showError(remoteUnlock.lastMessage ?: "解锁失败")
            }
        }
        applyUnlockUi()
    }

    /**
     * 把状态机的快照刷到控件上（提示条 + 两颗按钮的文案/可用性）。
     *
     * 只在这里改这些控件：状态机是唯一的判断点，界面只读它的结论。散在各处 `.text =` 的写法
     * 迟早出现「按钮写着开、远端其实已经关了」这种只能靠重连才自愈的不一致。
     */
    private fun applyRemoteControlUi() {
        val snapshot = remoteControl.snapshot()
        remoteNotice?.let { notice ->
            val text = snapshot.banner
            if (text == null) {
                notice.visibility = View.GONE
            } else {
                notice.text = text
                // 警告（锁屏中 / 降级 / 失败）用暖色，普通状态用冷色：这一条要能被一眼看见，
                // 又不能和画面上那条蓝色的几何读数混在一起。
                notice.setBackgroundColor(
                    if (snapshot.bannerKind == RemoteControlState.BannerKind.Warning) {
                        Color.parseColor("#CC5A3200")
                    } else {
                        Color.parseColor("#CC12365E")
                    },
                )
                notice.visibility = View.VISIBLE
            }
        }
        setDockRowValue(SessionDock.ROW_LOCK_SCREEN, snapshot.lockLabel)
        // 抽屉里的行是自绘的，没有 disabled 态：不压透明度的话「按不动」和「按了没反应」
        // 在用户眼里是同一件事。
        setDockRowEnabled(
            SessionDock.ROW_LOCK_SCREEN,
            !snapshot.lockRequested && !snapshot.lockBusy,
        )
        setDockRowValue(SessionDock.ROW_PRIVACY, snapshot.privacyLabel)
        setDockRowEnabled(SessionDock.ROW_PRIVACY, !snapshot.privacyBusy)
        applyUnlockUi()
    }

    /**
     * 解锁相关的界面（底栏那一格 + 抽屉里的两行）。
     *
     * 可用性只由 [RemoteUnlockState.gate] 决定：服务没跑、被控端没有交互会话、不知道锁没锁、
     * 次数用尽、有待回包 —— 每一种都必须**写清原因**（[RemoteUnlockState.gateReason]）。
     * 底栏那一格永远可点：点了就给原因，而不是压灰让用户猜「为什么不能点」。
     */
    private fun applyUnlockUi() {
        val remaining = remoteUnlock.maxAttempts - remoteUnlock.attemptsLeft
        setDockRowValue(
            SessionDock.ROW_UNLOCK,
            if (remaining > 0 && remoteUnlock.peerLocked == true) "剩 " + remoteUnlock.attemptsLeft + " 次" else "",
        )
        setDockRowEnabled(SessionDock.ROW_UNLOCK, remoteUnlock.canAttempt)
        setDockRowValue(SessionDock.ROW_UNLOCK_SERVICE, remoteUnlock.serviceLabel())
        setDockRowEnabled(SessionDock.ROW_UNLOCK_SERVICE, !remoteUnlock.serviceBusy)

        val gate = remoteUnlock.gate()
        dockSlotLabels[SessionDock.UNLOCK]?.text = remoteUnlock.gateLabel()
        dockSlots[SessionDock.UNLOCK]?.contentDescription = "远程解锁：" + remoteUnlock.gateLabel() +
            " —— " + remoteUnlock.gateReason().ifEmpty { "点一下输入被控端的 Windows 口令" }
        setSlotActive(SessionDock.UNLOCK, gate == UnlockGate.READY)
    }

    private fun onEchoReceived(text: String) {
        val s = session ?: return
        // 这条读循环收的是「除媒体之外的一切 JSON」：输入回显、统计、以及 schema_rev 12 的
        // 控制应答与 session.error。控制相关的先交给状态机，别混进回显读数里 ——
        // 用户看到的「回包：{...}」对排查没有价值，而它们对状态是有意义的事实。
        when (val inbound = RemoteControlInbound.parse(text)) {
            is RemoteControlInbound.Ack -> {
                handleControlAck(inbound.ack)
                return
            }
            is RemoteControlInbound.PeerError -> {
                remoteControl.onPeerError(inbound.error.code, inbound.error.message)
                applyRemoteControlUi()
                return
            }
            is RemoteControlInbound.UnlockServiceStateInbound -> {
                if (remoteUnlock.onServiceState(
                        inbound.seq,
                        inbound.running,
                        inbound.available,
                        inbound.reason,
                    )
                ) {
                    applyUnlockUi()
                    // 状态是从 SCM 实查来的，值得让用户看到「英文码之外的那一句」。
                    if (inbound.reason.isNotEmpty()) remoteServiceReason = inbound.reason
                }
                return
            }
            is RemoteControlInbound.LockState -> {
                // 宿主说真话：这是「已锁屏」唯一能复原的地方（出帧不算，见 RemoteControlState）。
                if (remoteControl.onPeerLockState(inbound.locked, inbound.seq)) {
                    applyRemoteControlUi()
                }
                if (remoteUnlock.onPeerLockState(inbound.locked, inbound.seq)) {
                    applyUnlockUi()
                }
                return
            }
            // 摄像头这一路的状态（schema_rev 21）：拒绝与错误都走这条，绝不静默。
            is RemoteControlInbound.CameraState -> {
                if (mediaSwitches.onState(
                        MediaKind.CAMERA,
                        inbound.cameraId,
                        inbound.state,
                        inbound.errorCode,
                        inbound.message,
                    )
                ) {
                    applyMediaUi()
                    // 被拒/失败要让用户看到那一句（不是只把小字变回去）。
                    if (mediaSwitches.camera.phase == MediaPhase.DENIED ||
                        mediaSwitches.camera.phase == MediaPhase.ERROR
                    ) {
                        showError(mediaSwitches.camera.hint())
                    }
                }
                return
            }
            // 麦克风这一路的状态（schema_rev 24）：与摄像头同一条链，只在解码/播放这一侧多一步。
            is RemoteControlInbound.AudioState -> {
                onAudioState(inbound)
                return
            }
            // 被控端外放静音的真值（schema_rev 29，COL-255）。合成的状态类上界里必须有这一支：
            // 漏掉它会让带 muted 的帧落进 `null ->`（"无关帧"），按钮就永远停在"未知"。
            is RemoteControlInbound.HostAudioState -> {
                onHostAudioState(inbound)
                return
            }
            null -> Unit
        }
        coordReadout.text =
            "坐标：—  ·  已连接  ·  已发送 ${s.sentCount} / 回显 ${s.echoCount}\n回包：${text.take(90)}"
    }

    private fun leaveSession() {
        // 用户主动离开：状态机据此撤掉保活通知。断线（socket 死了）走的是另一条路
        // （sessionDropped），那边不停界面，只把原因讲清楚。
        applyEffects(lifecycle.userDisconnect())
        connectStatus.visibility = View.GONE

        // 清空键盘面板的草稿：草稿从来没走到远端，所以「清空」不发任何东西（COL-265）。
        keyboardPanel?.clearDraft()
        keyboardPanel?.field?.clearFocus()
        hideIme()

        // 摄像头 / 麦克风是**被控端的设备**：断开前先发 stop，别在别人机器上留一支亮着的摄像头。
        mediaSwitches.stopAll(session)
        stopAudioPlayback("leave_session")
        // 控制页的五条通道一起回到不可用：上一场「开着」的状态带进下一场就是骗人。
        sessionControl.onSessionEnded()
        pictureDecoderStarted = false
        applyMediaUi()
        closeSessionResources()
        // 断开：先清状态再发 up（socket 已经关掉了，up 发不出去也必须把状态清掉）。
        releaseMouseButtons("disconnect")
        resetModifierLatch()
        videoPath.release()
        firstFrameRendered = false
        droppedOverlay.visibility = View.GONE
        // 信息面板随会话一起收：里面全是这条会话的读数，留着就是过期的真话。
        stopInfoTicker()
        infoRate.reset()
        peerDeviceId = null
        applyOverlay(SessionOverlay.NONE, "leave_session")
        // 断开会话就清掉几何：下一个被控端的分辨率与本次无关，留着旧比例会先摆错一帧。
        remoteVideoSize = null
        // ack 的那句话描述的是上一段会话的那一帧，留着它读数会拿旧桌面尺寸跟新帧对照。
        lastAckDesktop = null
        // 屏表同理：下一个被控端可能有完全不同的屏，留着旧的会让芯片指向不存在的屏。
        applyDisplays(emptyList())
        // 裁剪窗口 / 桌面尺寸 / 暂存 ack 都是**上一段会话**的事实，必须连倍数一起丢：
        // 重连（同进程不重启）时留着 source，新会话的落点会先按旧窗口换算，错位不会自愈。
        // 帧尺寸也在这一跳里清掉（见 RemoteViewport.resetForNewSession）。
        viewport.resetForNewSession()
        viewportReportGate.reset()
        planner.reset()
        refreshGeometry()
        videoPlaceholder.visibility = View.VISIBLE
        updateVideoPlaceholder()
        videoStats.visibility = View.GONE
        videoStats.text = ""
        sessionPane.visibility = View.GONE
        exitSessionUi()
        coordReadout.text = "坐标：—  ·  状态：未捕获"
        renderState()
        Toast.makeText(this, "已断开", Toast.LENGTH_SHORT).show()
    }

    /**
     * 收掉会话的网络资源：回环线程、socket、信令连接。
     *
     * 先置 `connected = false` 再关 socket：读循环的死亡回调会看这个标志，晚一步就会在
     * 主动断开的路径上再触发一次「断线」处理，界面先弹一个假断线再退出。
     */
    /** 重连成功后把现有 Surface 交回新会话解码器，并立刻要一颗桌面关键帧（否则画面全黑）。 */
    private fun rebindVideoAfterReconnect() {
        if (!::videoSurface.isInitialized) return
        val surface = videoSurface.holder.surface
        if (surface == null || !surface.isValid) return
        if (session == null) return
        videoPath.release()
        videoPath.onSurfaceReady(surface, android.os.SystemClock.elapsedRealtime())
        runCatching { session?.requestKeyframe() }
        android.util.Log.i("NYCDESK", "video_rebind after_reconnect ok=1")
    }

    private fun acquireSessionWakeLock() {
        if (sessionWakeLock != null) return
        val pm = getSystemService(POWER_SERVICE) as? android.os.PowerManager ?: return
        sessionWakeLock = pm.newWakeLock(
            android.os.PowerManager.PARTIAL_WAKE_LOCK,
            "NYCDesk:session",
        ).apply {
            setReferenceCounted(false)
            acquire()
        }
        android.util.Log.i("NYCDESK", "session_wakelock held=1")
    }

    private fun releaseSessionWakeLock() {
        sessionWakeLock?.let { lock ->
            runCatching { if (lock.isHeld) lock.release() }
            android.util.Log.i("NYCDESK", "session_wakelock held=0")
        }
        sessionWakeLock = null
    }

    private fun closeSessionResources() {
        releaseSessionWakeLock()
        // 会话结束：宿主那边已经自动撤掉隐私遮罩，界面必须跟着回到「关」——
        // 继续显示「隐私屏·开」就是在描述一个不存在的状态，而下一个被控端也不该继承它。
        // 放在这里而不是 leaveSession：断线（sessionDropped）与主动断开都必须走这一条。
        if (remoteControl.snapshot().banner != null ||
            remoteControl.privacyOn ||
            remoteControl.lockRequested
        ) {
            remoteControl.onSessionEnded()
            applyRemoteControlUi()
        }
        connected = false
        // 会话没了，占位读数也就没有刷新对象：节拍必须停，否则每秒空转一次。
        videoDiagHandler.removeCallbacks(videoDiagTick)
        decoderErrorText = null
        // 文件传输与会话同寿：断开时取消进行中的那份（对端据此删掉 .part），再停推进线程。
        fileTransfer?.stop()
        fileTransfer = null
        echoThread?.interrupt()
        session?.close()
        signaling?.close()
        echoThread = null
        session = null
        signaling = null
    }

    /**
     * 会话断线：资源收掉，界面留在会话页并把原因摆出来。
     *
     * 为什么不像主动断开那样退回连接页：用户可能只是切出去看了一眼消息，回来发现会话没了。
     * 直接把人踢回连接页，他会以为自己点了什么；留一帧定格画面 + 一句原因 + 一个出口，
     * 才知道发生了什么、下一步该做什么。
     */
    private fun sessionDropped(reason: String) {
        closeSessionResources()
        // 断线：远端可能还按着我们锁住的键，本地状态必须回到「什么都没按」。
        releaseMouseButtons("dropped")
        videoPath.release()
        firstFrameRendered = false
        val notice = SessionDropNotice.forSessionDrop(reason)
        droppedTitle.text = notice.title
        droppedReason.text = reason
        droppedGuidance.text = notice.guidance
        droppedOverlay.visibility = View.VISIBLE
        // 会话在控制页（没进画面）上死掉时，断线浮层在画面那一层里，用户看不到：
        // 控制页自己说出原因，并让五条通道一起变灰 —— 否则按钮还写着「关」，点了只会收到
        // 「尚未连接」这种对一个刚断的会话没有意义的回答。
        sessionControl.onSessionEnded()
        if (::controlPane.isInitialized) {
            controlNotice.text = notice.title + "：" + reason + "\n" + notice.guidance
            controlNotice.visibility = View.VISIBLE
            applyControlUi()
        }
    }

    /**
     * 执行状态机给出的动作。
     *
     * 状态机只管「该做什么」，这里负责真正碰 Service 与界面 —— 这样 Android 依赖不会漏进
     * 那个能被 JVM 单测覆盖的类里。
     */
    private fun applyEffects(effects: List<SessionLifecycle.Effect>) {
        for (effect in effects) {
            when (effect) {
                SessionLifecycle.Effect.StartKeepAlive -> {
                    // 握手全程在 FGS 下进行是「切后台不掉线」的前提；这一行与服务的
                    // fgs.foreground 一起证明它真的起来了（被系统拒绝时服务自己会记一行）。
                    val ok = SessionForegroundService.start(this, sessionEndpoint)
                    Log.i(TAG, "fgs.start endpoint=$sessionEndpoint requested=$ok")
                }
                SessionLifecycle.Effect.StopKeepAlive -> SessionForegroundService.stop(this)
                SessionLifecycle.Effect.ResumeVideo -> resumeVideo()
                is SessionLifecycle.Effect.SessionDropped -> sessionDropped(effect.reason)
            }
        }
    }

    /**
     * 回到前台且会话仍在：把画面几何重算一次。
     *
     * 解码器本身由 SurfaceHolder 回调重建（DecoderSlot 那条链路，见 launchDecoder），
     * 这里只负责「窗口尺寸可能变了」这件事 —— 不重算，画面会按旧比例摆一帧。
     */
    private fun resumeVideo() {
        refreshGeometry()
    }

    /**
     * 发一条**控制帧**并接住失败。
     *
     * 控制帧丢了就是「用户以为做了、其实没做」（切屏没切过去、隐私屏没盖上），所以
     * [SessionClient] 对它们保留抛 `IOException`；而 UI 线程没有统一的异常出口，
     * 接不住就是一次闪退。这里接住之后按**断线**收场：写通道坏了，会话本来也活不下去，
     * 让用户看到「会话已断开 + 原因」，比让他在一个写不出去的会话里继续点要诚实。
     *
     * 输入帧不走这里：它们在链路已死时由 [SessionClient] 静默丢弃（见 `enqueue` 的说明）——
     * 一次鼠标移动落到死连接上没有语义，不值得为它结束界面。
     *
     * @return true = 已入队；false = 没发出去（已按断线处理）
     */
    private fun sendControl(action: String, send: () -> Unit): Boolean {
        val failure = ControlSend.attempt(action, send) ?: return true
        Log.w(TAG, "send_failed action=$action reason=$failure")
        sessionDropped(failure)
        return false
    }

    /**
     * 请求宿主立刻发一个关键帧；不在会话中或输入线程已关闭时什么也不做。
     *
     * reason 用 `Recovery`（[SessionClient.requestKeyframe] 的默认值）：这一条只在
     * 「换过 Surface、新解码器没有参考帧」时发，宿主据此**不走**按帧数的退避（COL-264）。
     */
    private fun requestKeyframe() {
        val client = session ?: return
        try {
            inputExecutor.execute {
                try {
                    client.requestKeyframe()
                } catch (e: Exception) {
                    Log.w(TAG, "keyframe request failed: ${e.javaClass.simpleName} ${e.message}")
                }
            }
        } catch (e: java.util.concurrent.RejectedExecutionException) {
            Log.w(TAG, "keyframe request skipped: input executor shut down")
        }
    }

    /**
     * 申请通知权限（API 33+）。
     *
     * 前台服务在 13 上需要 POST_NOTIFICATIONS 才能把通知摆到通知栏；用户拒绝时服务仍能起来
     * （保活效果差一档，但会话照常），所以这里**不拦截连接流程**，也不根据结果做任何分支。
     */
    private fun requestNotificationPermission() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.TIRAMISU) return
        if (checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) ==
            PackageManager.PERMISSION_GRANTED
        ) {
            return
        }
        requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), REQUEST_NOTIFICATIONS)
    }

    private fun showError(message: String) {
        errorText.text = message
        errorText.visibility = View.VISIBLE
        note("失败：" + message)
    }

    // ---------------- 会话控制页（COL-267） ----------------

    /**
     * 控制页：连接成功后的落地页。会话状态 + 五条通道 + 断开，**不进入画面**。
     *
     * 为什么风格与连接页同一套（卡片流）：用户在同一个 App 里从主控端页发起连接，落回来的是
     * 同一张皮的另一个页面才不突兀；而画面是全屏沉浸式的另一层（[enterSessionUi]），两者
     * 互相切换，不叠在一起。
     */
    /**
     * 「会话」卡：对端、链路、RTT 三行以内，加一行（只在出错时出现的）提示。
     *
     * 拆出来不是为了让 buildControlPage 过 detekt 的行数阈值，而是这一块自己有完整的语义：
     * 它画的是「我连到哪了」，与下面那张「五条通道各自开关」的通道卡没有关系。
     */
    private fun buildControlStatusCard(): View {
        val statusCard = ui.card("会话", null)
        controlMetaText = TextView(this).apply {
            text = ""
            textSize = 12f
            setTextColor(ui.color(R.color.nyc_text_muted))
            // 这串是把十几项链路读数用「 · 」连起来的诊断条（对端 / 信令 / pin / 打洞 / RTT /
            // STUN / SRP / 身份…），原样铺开在控制页上就是一小段乱码墙。这里只留三行：
            // 「连到哪、走的哪条路、快不快」。完整读数在信息面板（更多 → 详情）里一字不少。
            maxLines = 3
            ellipsize = android.text.TextUtils.TruncateAt.END
        }
        statusCard.body.addView(controlMetaText, ui.matchWrap())
        controlNotice = TextView(this).apply {
            text = ""
            textSize = 12f
            setTextColor(ui.color(R.color.nyc_danger))
            visibility = View.GONE
            setPadding(0, dp(6), 0, 0)
        }
        statusCard.body.addView(controlNotice, ui.matchWrap())
        return statusCard.root
    }

    /**
     * 「文件」卡：远端目录（路径 / 上一级 / 列表 / 出错说明）+ 上传按钮 + 两个方向的传输行。
     *
     * 为什么单独一个函数：buildControlPage 已经接近 detekt 的行数阈值，而这一块自己的语义
     * 完整（它在回答"对面有什么、我要哪一个"）。拆开之后两处各改各的，不会互相踩行数。
     */

    private fun buildControlPage(): View {
        val scroll = ScrollView(this).apply {
            setBackgroundColor(ui.color(R.color.nyc_bg))
            isFillViewport = true
        }
        val col = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(12), dp(10), dp(12), dp(16))
        }
        scroll.addView(
            col,
            FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT,
            ),
        )

        val head = TextView(this).apply {
            text = "会话控制"
            textSize = 20f
            setTextColor(ui.color(R.color.nyc_text))
            setPadding(0, 0, 0, dp(10))
            contentDescription = "会话控制页：五条通道各自开关，点远程桌面才进入画面"
        }
        col.addView(head)

        col.addView(buildControlStatusCard(), ui.cardParams())

        // 五条通道：两列网格，顺序固定（远程桌面 / 声音 / 摄像头 / 静音 / 文件）。
        //
        // 为什么从「五行整行」改成网格（用户 2026-12-12：按钮和布局太难看）：五条通道各占
        // 一整行时，每条都要塞名字 + 状态 + 一行说明，屏上绝大多数像素落在「说明」上；
        // 换成两列方块之后，一眼扫的是「哪几块亮着」。
        //
        // 摄像头：入口是这张卡里的「摄像头」一行，画面是浮窗（可拖/可缩放，见
        // [buildCameraWindow]）—— 2026-12-14 用户先要「文件按钮下面那块」，随后要它浮起来可动，
        // 固定嵌在卡里显示不全（原话：「不是浮动的可移动，也不能进行缩放，所以显示不全」）。
        val lanesCard = ui.card("通道", null)
        lanesCard.body.addView(buildControlLanes())
        col.addView(lanesCard.root, ui.cardParams())

        // 用户 2026-12-16：控制页这张「文件」卡整张删掉（「正在读取远端目录」「还没有传输」都是无用内容）。

        val disconnect = barButton("断开") { confirmDisconnect() }.apply {
            contentDescription = "断开当前会话"
            setTextColor(ui.color(R.color.nyc_danger))
        }
        col.addView(disconnect, LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, dp(UiPalette.TOUCH_DP),
        ))
        return scroll
    }

    /** 一枚通道按钮：标题行（名字 + 状态词）+ 副标题（灰态的原因 / 开关的说明）。 */
    /**
     * 五条通道排成五行**系统开关**（用户 2026-12-12：通道按钮还是太丑、太大，「用正常的工具栏开关就可以」）。
     *
     * 为什么放弃自绘的大方块：那套形状最初是为了「连上之后不进画面也能开关」，于是每条通道都被
     * 画成一枚能点的卡片 —— 五枚叠起来占掉大半屏，而它们表达的信息只有「开 / 关」两个字。系统开关
     * 本身就把这两件事做对了：状态一眼可辨，点击热区、读屏与放大镜都是平台给的。
     */
    private fun buildControlLanes(): View {
        val lanes = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        ControlLane.values().forEachIndexed { index, lane ->
            if (index > 0) {
                // 分割线只画在行之间，不画在最后一行下面：卡片自带内边距，多一条线是多余的。
                lanes.addView(
                    View(this).apply { setBackgroundColor(ui.color(R.color.nyc_border)) },
                    LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(1)),
                )
            }
            lanes.addView(buildControlLaneRow(lane), ui.matchWrap())
        }
        return lanes
    }

    /**
     * 一条通道 = 一行：名字（+ 只在不可用时出现的原因）+ 右侧开关。
     *
     * 整行可点，不只是开关：开关的可点面只有 36dp 宽，而用户的手指落在这一行任何地方都该算
     * 「我要开关这条」。开关自身设成 `isClickable=false`，让点击一路冒泡到整行 —— 若两处各接
     * 一个监听，一次点击会被处理两遍（开→关→开），在弱网下就是「点了没反应」。
     */
    private fun buildControlLaneRow(lane: ControlLane): View {
        val row = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            minimumHeight = dp(LANE_ROW_DP)
            isClickable = true
            isFocusable = true
            setPadding(0, dp(4), 0, dp(4))
        }
        val texts = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }
        val label = TextView(this).apply {
            text = ControlPageText.shortLabel(lane)
            textSize = 15f
            setTextColor(ui.color(R.color.nyc_text))
        }
        val hint = TextView(this).apply {
            textSize = 11f
            setTextColor(ui.color(R.color.nyc_text_muted))
            setPadding(0, dp(2), 0, 0)
            visibility = View.GONE
        }
        texts.addView(label, ui.matchWrap())
        texts.addView(hint, ui.matchWrap())
        row.addView(texts)
        // 「文件」不是一条开/关的通道，而是一个**要去操作的地方**（用户 2026-12-15 定，2026-12-18 再确认）：
        // 右侧放按钮（动词「打开」），不是开关（状态词「开/关」）。其余四条仍然是系统开关。
        // 两者都挂在整行的点击上：按钮自己不接监听，避免一次点击被处理两遍。
        if (lane == ControlLane.FILE) {
            row.addView(
                ui.action(ControlPageText.FILE_ACTION_LABEL) {
                    onControlLaneTapped(ControlLane.FILE)
                }.apply {
                    contentDescription = ControlPageText.fileActionDescription()
                },
            )
        } else {
            val toggle = android.widget.Switch(this).apply {
                isClickable = false
                isFocusable = false
            }
            row.addView(toggle)
            controlSwitches[lane] = toggle
        }
        row.setOnClickListener { onControlLaneTapped(lane) }
        controlTiles[lane] = row
        controlTileLabels[lane] = label
        controlTileHints[lane] = hint
        return row
    }


    /**
     * 点一条通道：转发给 [sessionControl]，界面只负责刷新。
     *
     * 不在这里写任何「点声音顺手也进画面」之类的组合动作 —— 五条通道互相独立正是这一批的
     * 唯一产品事实（见 `SessionControlTest`）；组合逻辑一旦进了点击回调，就再也测不红了。
     */
    @Suppress("NestedBlockDepth") // when(5 通道) × 回调嵌套是产品结构本身，不是可再抽的层级。
    private fun onControlLaneTapped(lane: ControlLane) {
        val reason = when (lane) {
            ControlLane.DESKTOP -> sessionControl.toggleDesktop(controlLink)
            ControlLane.AUDIO -> sessionControl.toggleAudio(controlLink)
            ControlLane.CAMERA -> sessionControl.toggleCamera(controlLink)
            ControlLane.MUTE -> sessionControl.toggleMute(controlLink)
            // 用户 2026-12-15：「控制界面的文件开关改为按钮，点击按钮打开文件管理页面」。
            // 文件不是「开/关一条通道」，而是一个要去操作的地方：点它直接进文件管理页，
            // 通道开关由页面自己按需打开（页面里两侧面板即本地/被控端）。
            ControlLane.FILE -> run {
                if (session == null) {
                    showError("还没有连接，无法打开文件管理")
                    null
                } else {
                    // 文件通道本身是「默认拒绝」的服务端能力：进页面前先把它打开，
                    // 失败也只提示、不挡住页面（本地侧照样能浏览）。
                    val filesReason = sessionControl.toggleFiles(controlLink)
                    if (filesReason != null) {
                        Toast.makeText(this, filesReason, Toast.LENGTH_LONG).show()
                    }
                    openFileManager()
                    null
                }
            }
        }
        Log.i(
            TAG,
            "control_tap=" + lane.name.lowercase() +
                " phase=" + sessionControl.lane(lane).phase +
                " desktop=" + sessionControl.desktopOn +
                " reason=" + (reason ?: "-"),
        )
        applyControlUi()
        if (reason != null) Toast.makeText(this, reason, Toast.LENGTH_LONG).show()
    }

    /**
     * 五条通道的界面投影：标题里的状态词、副标题的原因、底色、读屏文案一起刷。
     *
     * 灰态**必须**带原因（对端不支持 / 被拒 / 未连接）：只把字变灰，用户会一直点一个
     * 永远不会变的东西 —— 这正是用户之前报过的「点了没反应」。
     */
    private fun applyControlUi() {
        if (!::controlPane.isInitialized) return
        for (lane in ControlLane.values()) {
            val view = sessionControl.lane(lane)
            val word = when (view.phase) {
                LanePhase.ON -> "开"
                LanePhase.OFF -> "关"
                LanePhase.UNAVAILABLE -> "不可用"
            }
            controlTileLabels[lane]?.text = ControlPageText.shortLabel(lane)
            // 开关只反映状态：点它不会直接发消息（点击由整行处理），所以它不会与回执打架。
            // 「文件」那一行右侧是按钮，没有开关可刷（见 buildControlLaneRow）。
            controlSwitches[lane]?.isChecked = view.phase == LanePhase.ON
            controlSwitches[lane]?.isEnabled = view.phase != LanePhase.UNAVAILABLE
            // 原因只在「不可用」时出现：开关两态的说明是常识别，常显只会把网格撑成说明书。
            controlTileHints[lane]?.apply {
                text = view.hint
                visibility =
                    if (ControlPageText.hintVisible(view.phase)) View.VISIBLE else View.GONE
            }
            controlTiles[lane]?.apply {
                alpha = if (view.phase == LanePhase.UNAVAILABLE) 0.6f else 1f
                contentDescription = if (lane == ControlLane.FILE) {
                    ControlPageText.fileActionDescription()
                } else {
                    lane.label + "：" + word + " —— " + view.hint
                }
            }
            controlTileLabels[lane]?.setTextColor(
                if (view.phase == LanePhase.UNAVAILABLE) {
                    ui.color(R.color.nyc_text_muted)
                } else {
                    ui.color(R.color.nyc_text)
                },
            )
        }
        applyCameraWindow()
    }

    /**
     * 五条通道的发送端：媒体两路直接交给会话（与底栏同一个发送实现），
     * 画面与文件是本地界面动作（没有对应的协议消息，见报告里的协议缺口）。
     *
     * 媒体那五条**不在这里判「有没有会话」**：交给 [mediaLink]，由会话引用一处回答。
     * 曾经写成 `session?.startCamera() ?: NOT_CONNECTED`，而发送成功返回的也是 `null`，
     * 于是每一次成功的摄像头请求都被报成「尚未连接」（宿主那边同时收到了 `camera_request`）。
     */
    private val controlLink = object : ControlLink {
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

    /** 在控制页里展开文件面板（滚动到能看到发送按钮的位置）。 */
    private fun openControlFilePanel() {
        // 用户 2026-12-16：控制页那张文件卡已删除（改为按钮 + 独立文件管理页）。
        // 这里只负责把通道能力打开并进入文件管理页，不再展开任何页内面板
        // —— 旧实现直接碰 `controlFileBody`，卡片删掉之后就成了真崩溃
        // （真机 crash：lateinit property controlFileBody has not been initialized）。
        remoteBrowser?.start()
        openFileManager()
    }


    /** 连接成功后的落地：控制页（不是画面）。 */
    private fun enterControlUi() {
        acquireSessionWakeLock()
        rebindVideoAfterReconnect()
        sessionControl.onSessionReady(controlLink)
        topBar.visibility = View.GONE
        bottomNav.visibility = View.GONE
        statusBar.visibility = View.GONE
        sessionPane.visibility = View.GONE
        controlPane.visibility = View.VISIBLE
        applyImmersive(false)
        // 断线提示只属于上一次断掉的那条会话：新会话落地时必须清掉。
        controlNotice.visibility = View.GONE
        controlNotice.text = ""
        applyControlUi()
    }

    /**
     * 进入画面：只有这一条路会起视频解码。
     *
     * 解码器每段会话只起一次：退出画面再进来不该重建（重建会把首帧闸门与像素尺寸全部重来
     * 一遍，用户看到的是第二块黑屏）。会话断开时那个标志由 [leaveSession] 清掉。
     */
    private fun enterPictureUi() {
        if (!::controlPane.isInitialized) return
        controlPane.visibility = View.GONE
        enterSessionUi()
        // 画布随控制页一起离开屏幕（Surface 销毁 → 解码器按身份拆掉，见 buildCameraCanvas）。
        // 不再有「把接流目标交给另一块面」这件事：只有一块画布。
        if (!pictureDecoderStarted) {
            pictureDecoderStarted = true
            startVideoDecoder()
            videoDiagHandler.removeCallbacks(videoDiagTick)
            updateVideoPlaceholder()
            videoDiagHandler.postDelayed(videoDiagTick, VIDEO_DIAG_TICK_MS)
        }
    }

    /**
     * 退出画面回控制页：会话不断、五条通道的状态一条不动。
     *
     * 这里刻意**不做**任何 stop：画面是本地解码，退出它不等于结束会话（用户的原话是
     * 「退出来还在这个会话里」）；摄像头/麦克风是**被控端的设备**，它们只能由各自的开关关。
     */
    private fun leavePictureUi() {
        if (!::controlPane.isInitialized) return
        // 画面上按住的键与鼠标键先放掉：离开这一层之后没有任何界面能再收到它们的抬起事件。
        releaseAllKeys("leave_picture")
        releaseMouseButtons("leave_picture")
        hideIme()
        applyOverlay(SessionOverlay.NONE, "leave_picture")
        sessionPane.visibility = View.GONE
        applyImmersive(false)
        controlPane.visibility = View.VISIBLE
        applyControlUi()
    }

    /**
     * 进入会话界面：画面占满整块屏幕。
     *
     * 三件事必须一起做，少一件都对不上用户预期：
     *   1. 隐藏顶栏与页签 —— 它们占的一百多 dp 正是画面最缺的高度；
     *   2. 隐藏系统状态栏/导航栏（沉浸式，边缘划出可临时显示）；
     *   3. 显示会话层并立刻重算几何 —— 宽高要在这一刻才最终确定。
     *
     * 退出时**必须全部反向恢复**：不恢复的话，退出会话后通知栏、返回键都摸不到。
     */
    private fun enterSessionUi() {
        topBar.visibility = View.GONE
        bottomNav.visibility = View.GONE
        statusBar.visibility = View.GONE
        if (::controlPane.isInitialized) controlPane.visibility = View.GONE
        sessionPane.visibility = View.VISIBLE
        applyImmersive(true)
        // 还要再补两次：这一刻顶层 DecorView 往往还没附着/测量完，第一次 hide() 会被系统
        // 当成「窗口还没准备好」而静默忽略（真机实测：status bar 仍在，DecorView 只有 2316px）。
        // 等布局落定后再进一次，才是真正生效的那一次。
        sessionPane.post { if (connected) applyImmersive(true) }
        sessionPane.postDelayed({ if (connected) applyImmersive(true) }, 300)
        planner.reset()
        refreshGeometry()
        // 第一次进会话时底栏与面板可能都还没测量过（会话层之前是 GONE）：布局落定后补一次摆位。
        sessionPane.post { placeSheet() }
    }

    private fun exitSessionUi() {
        // 标识只对「这一次会话」成立：会话结束就撤掉，下一次重新判定。
        sessionBadge = null
        if (::unencryptedBadge.isInitialized) unencryptedBadge.visibility = View.GONE
        // 控制页也是会话层：会话结束时一起收掉，不然返回按钮会落在一块没有会话的页面上。
        if (::controlPane.isInitialized) controlPane.visibility = View.GONE
        topBar.visibility = View.VISIBLE
        bottomNav.visibility = View.VISIBLE
        statusBar.visibility = View.VISIBLE
        applyImmersive(false)
        // 面板一律收起：会话结束了还开着输入区或详情，用户不知道该从哪下手。
        // 诊断读数与鼠标面板的位置仍然记住（它们跨会话有意义）。
        applyOverlay(SessionOverlay.NONE, "exit_session")
    }

    /**
     * 沉浸式全屏：进会话隐藏状态栏与导航栏，退出恢复。
     *
     * 两套 API 都写：API 30 起 `WindowInsetsController` 是正统写法，
     * 更老的系统（本机 minSdk 24）只有 `systemUiVisibility` 那组 flag。
     * 刻意保留 LAYOUT_* 标志：没有它们，隐藏状态栏时画面会整体上移一跳。
     */
    private fun applyImmersive(on: Boolean) {
        Log.i("NYCDESK", "immersive=$on decor=${window.decorView.width}x${window.decorView.height}")
        // 三条路一起走：
        //   1. FLAG_FULLSCREEN —— 最老、被各家 ROM 认的最多的一条（MIUI 上只有它一定生效）；
        //   2. legacy systemUiVisibility —— 通知栏/导航栏的沉浸式（边缘划出临时显示）；
        //   3. API 30+ 的 WindowInsetsController —— 官方新写法，非 MIUI 机器上更干净。
        // 单独用 3 在本机实测**无效**（hide() 之后 DecorView 反而从 2400 收回到 2316，
        // 状态栏照旧）。宁可三条都写：它们语义一致，重复设置没有副作用。
        if (on) {
            window.addFlags(WindowManager.LayoutParams.FLAG_FULLSCREEN)
        } else {
            window.clearFlags(WindowManager.LayoutParams.FLAG_FULLSCREEN)
        }

        // 刘海/挖孔屏：默认 cutout 模式下窗口**不许**延伸到挖孔那一条，于是「隐藏状态栏」
        // 之后顶部仍留着 84px 的黑条（本机实测 DecorView 卡在 1080×2316，正是挖孔高度）。
        // 全屏时放开到 shortEdges，画面才能真正铺满 2400。
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            window.attributes = window.attributes.apply {
                layoutInDisplayCutoutMode = if (on) {
                    WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
                } else {
                    WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_DEFAULT
                }
            }
        }

        @Suppress("DEPRECATION")
        window.decorView.systemUiVisibility = if (on) {
            View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or
                View.SYSTEM_UI_FLAG_FULLSCREEN or
                View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or
                View.SYSTEM_UI_FLAG_LAYOUT_STABLE or
                View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN or
                View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
        } else {
            0
        }

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            val controller = window.insetsController ?: return
            if (on) {
                window.setDecorFitsSystemWindows(false)
                controller.systemBarsBehavior =
                    WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
                controller.hide(WindowInsets.Type.systemBars())
            } else {
                window.setDecorFitsSystemWindows(true)
                controller.show(WindowInsets.Type.systemBars())
            }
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
        }
    }

    /** 收起系统软键盘（断开/切页时用，避免键盘悬在一个已关闭的会话上）。 */
    private fun hideIme() {
        val manager = getSystemService(INPUT_METHOD_SERVICE) as? InputMethodManager ?: return
        val token = keyboardPanel?.field?.windowToken ?: currentFocus?.windowToken ?: return
        manager.hideSoftInputFromWindow(token, 0)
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
        // 先停止接收摄像头帧并让录像工作线程完成 MP4 封装，避免留下未完成的媒体文件。
        cameraRecorder?.stop()
        cameraRecorder = null
        cameraRecordingToken = null
        // 桌面录屏同样要收尾：Activity 没了录像线程还挂着的话，MP4 永远等不到发布。
        screenRecorder?.stop()
        screenRecorder = null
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

    private fun renderState() {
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
    private fun note(line: String) {
        val add = {
            connectLog.add(line)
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
    private fun refreshSettings() {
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
    private fun loadDefaultPort(): Int = getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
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

    private fun copyText(label: String, value: String) {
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
}
