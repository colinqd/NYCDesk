package com.nycdesk.app.net

import com.nycdesk.app.input.DoubleTapFramer
import com.nycdesk.app.input.InputCoalescer

import com.nycdesk.app.session.state.MediaLink
import com.nycdesk.app.session.state.SessionMediaSender
import com.nycdesk.app.crypto.Srp6a
import com.nycdesk.app.input.NormalizedPoint
import com.nycdesk.app.media.KeyframeResync
import com.nycdesk.app.media.MediaHeader
import com.nycdesk.app.protocol.ParameterSetCache
import com.nycdesk.app.media.VideoFrameAssembler
import com.nycdesk.app.protocol.AudioMsg
import com.nycdesk.app.protocol.HostAudioMsg
import com.nycdesk.app.protocol.CursorMsg
import com.nycdesk.app.protocol.Base64
import com.nycdesk.app.protocol.FileBrowseMsg
import com.nycdesk.app.protocol.FileOpsMsg
import com.nycdesk.app.protocol.FileInbound
import com.nycdesk.app.protocol.ClipboardMsg
import com.nycdesk.app.protocol.FileChannelMsg
import com.nycdesk.app.protocol.FileMsg
import com.nycdesk.app.protocol.Json
import com.nycdesk.app.protocol.Msg
import com.nycdesk.app.protocol.RemoteControlInbound
import com.nycdesk.app.protocol.str
import java.io.Closeable
import java.io.EOFException
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream
import java.net.InetSocketAddress
import java.net.Socket
import java.net.SocketTimeoutException
import java.nio.charset.StandardCharsets
import android.os.Build
import android.os.SystemClock
import android.util.Log
import javax.net.ssl.SNIHostName
import javax.net.ssl.SNIServerName
import javax.net.ssl.SSLContext
import javax.net.ssl.SSLParameters
import javax.net.ssl.SSLSocket
import java.math.BigInteger
import java.util.ArrayDeque
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock

private const val TAG = "NycDeskSession"

/** 写队列上限（帧数）。一帧几十到几百字节，256 帧约几十 KB：吸得下一次手势爆发，又不至于把"链路已经卡住"藏起来。 */
private const val WRITE_QUEUE_CAPACITY = 256

/** 待取回包队列上限（条）。输入回显/控制应答积压时丢最旧，避免无界增长（F-13）。 */
private const val PENDING_CAPACITY = 256

/** 推送消息的候选键（快筛用）：命中任意一个才解析 JSON 判 [SessionClient.isPushBody]。 */
private val PUSH_CANDIDATE_KEYS = listOf(
    "\"muted\"",
    "\"sample_rate\"",
    "\"host_recv_us\"",
    "\"action\"",
    "\"state\"",
)

/** 队列里全是控制帧（= 写线程卡在 socket 上）时，控制帧入队最多等多久。见 [SessionClient.controlEnqueueTimeoutMs]。 */
private const val WRITE_CONTROL_TIMEOUT_MS = 2_000L

/** [SessionClient.close] 等写线程退出的上限：socket 已经关了，写线程必然从 write 里返回，但 close 不能被它拖住。 */
private const val WRITE_CLOSE_JOIN_MS = 500L

private const val WRITE_THREAD_NAME = "nycdesk-p2p-writer"

/** 链路速率估计的滑窗（毫秒）。见 [SessionClient.trackLinkRate]。 */
private const val RATE_WINDOW_MS = 250L

/**
 * 会话 pin 一栏的统一文案（三端同一句，2026-12-03 方案 §P1）。
 *
 * 为什么要写成常量而不是让每个页面各写一份：同一条安全承诺在 Android、桌面壳、文档里
 * 各写一遍，迟早出现「一端说必填、另一端说可选」——用户看到的说法不一致，就没法判断
 * 留空到底意味着什么。单测按同一句字面量钉住（三端各一条）。
 */
const val SESSION_PIN_HINT = "会话 pin（可选）：填了就严格校验，留空则由配对码认证"

/**
 * P2P 会话通道：TLS 1.3 优先、失败回退 1.2（pin 固定服务端身份）+ `[u32 LE 长度][payload]` 帧，对接被控端 host_runner。
 *
 * 传输口径与桌面端一致：**默认加密**。会话 pin 可选（v1.19）——留空时身份由配对码
 * （SRP-6a）承担；只有"没 pin 也没码"才退到明文，而那一条只剩单测与联调（见 [connect]）。
 * 被控端从 native v1.9 起在 P2P 端口终止 TLS，明文连接会被它拒绝——所以"忘了加密"的表现是
 * 连不上，而不是悄悄明文跑了一整场会话。
 *
 * 地址来自 signaling.lookup_reply.candidates；帧格式与 native transport/framing.hpp 一致。
 * 同一条连接混流两类载荷，按首字节判别（对齐 video_wire.cpp:38-42）：
 *   - `{`(0x7B) → 控制 JSON（echo / SRP 消息），进 [pending] 供 [readEcho]/[readFrameTimeout]；
 *   - `0x02`（kProtocolVersion）→ 媒体包，喂 [assembler] 重组，收齐后回调 [onFrame]。
 *
 * host 带 --echo-input 时回发 Input JSON，[startEchoLoop] 用回环证明对端真的解出来了；
 * host 带 --video 时主动推 H.264 媒体帧（无需订阅），[onFrame] 交给 MediaCodec 上屏。
 */
class SessionClient(
    private val host: String,
    private val port: Int,
    private val timeoutMs: Int = 6_000,
    /**
     * 被控端叶子证书 SPKI pin（64 位 hex），来自端点配置的 `pins`。
     *
     * **可选**（v1.19，方案 §P1）：
     *   * 非空 = 用户钉了身份，握手内部严格比对；
     *   * 空   = 不钉身份，由 [pairingCode]（SRP-6a）认两端。见 [connect] 的三种组合。
     *
     * `null` 或空串都按"没填"处理；明文只剩"没 pin 也没码"这一条（只有单测的假 host 与
     * DevTrust 的联调模式会走），与 native 的「认证不能两头都空」同一条判据。
     */
    private val pinHex: String? = null,
    /**
     * 本次会话的配对码（非空 = 会用 [srpHandshake] 认身份）。
     *
     * 它参与的是**传输口径**的选择，不只是握手参数：没有它，空 pin 的会话既没有身份也
     * 没有兜底，只能退到明文（那是测试/联调口径）。有了它，空 pin 也能走 TLS —— 身份由
     * SRP 承担，这正是「留空则由配对码认证」的落地方式。
     */
    private val pairingCode: String? = null,
    /**
     * 中继授权（信令 105 推送）。null = 直连候选，**既有路径一行未改**。
     *
     * 非 null 时唯一的差别是"谁先说话"：直连是 TCP 之后立刻 TLS；中继是 TCP 之后先跑
     * [RelayPrelude]（一次性票据 + 配对），配上了才轮到 TLS。TLS 与 pin 校验本身完全复用
     * 下面同一段代码——中继只换传输，不换身份判据。
     */
    private val relay: RelayEndpoint? = null,
    /**
     * **直连**那一段 TCP 的建连预算（毫秒）。默认与 [timeoutMs] 相同 = 既有行为。
     *
     * 单独一个参数是因为它回答的问题不一样：`timeoutMs` 是"这一段链路允许有多慢"（公网可行），
     * 而直连到局域网候选时同网段 RTT 是个位数毫秒，2 秒不答就是不在了——等 6 秒只是把
     * 一次必然失败的连接拖长给用户看（见 [CandidateRouting]）。
     * 中继路径不看这个值：中继地址是公网，票据还是一次性的，预算仍按 [timeoutMs]。
     */
    private val connectTimeoutMs: Int = timeoutMs,
    /**
     * UDP 打洞参数（NYCD-158）。null = 本次会话不试打洞，**既有路径一行未改**。
     *
     * 非 null 时先试打洞：成功则把"已经打通的可靠流"当成原始流交给会话 TLS（pin/SRP 一字不改）；
     * 失败则回落下面原有的 TCP/中继路径，并把**卡在哪一级**写进 [udpFallbackLine]。
     */
    private val udpOffer: P2pChannel.Offer? = null,
    /**
     * 中继候选链（[RelayTargets.chain]）：广告地址只是第一个，后面还跟着本次会话**已经验证过**
     * 的信令入口。空 = 只拨授权里的那个地址（旧的单目标行为）。
     */
    private val relayTargets: List<RelayTargets.Candidate> = emptyList(),
) : Closeable, MediaLink, SessionMediaSender {
    private var socket: Socket? = null

    /**
     * 会话输出流。**只在写线程上被写**（见 [writeFrame]）；建链线程写它、写线程读它，所以 volatile。
     */
    @Volatile
    private var output: OutputStream? = null
    private var input: InputStream? = null

    /** 本次会话是否真的经中继建立（界面据此显示"中继"，而不是把直连谎报成中继）。 */
    var viaRelay: Boolean = false
        private set

    /** 本次会话是否真的走成了打洞（界面据此显示 `udp_punched`）。 */
    var viaUdpPunched: Boolean = false
        private set

    /** 打洞阶段量到的往返 RTT（毫秒；0 = 没量到）。面板那一行 `rtt=` 用它。 */
    var udpPunchRttMs: Long = 0
        private set

    /**
     * 中继候选链里被跳过的那些地址（`relay=tried=[2408:…]:8443(no_route)`）。
     *
     * null = 第一个就通（没有换目标）。面板要显示它：静默换目标会让"地址族不对"和
     * "端口没放行"看起来一样，而这两件事的处置完全不同。
     */
    var relayTriedLine: String? = null
        private set

    /** 打洞成功时面板/日志的那一行（含 srflx、映射行为、初始 RTO 与"是否更快"的对照）。 */
    var udpPathLine: String? = null
        private set

    /**
     * 打洞失败时的那一行：`path=udp_fallback stage=<config|stun|punch|tls> reason=…`。
     *
     * 单独留一个字段是因为它要**原样**进日志与面板：用户反馈"连不上"时，
     * 这一行是唯一能看出卡在哪一级的东西（STUN 不通 vs 打洞不通 vs 流上 TLS 没成）。
     */
    var udpFallbackLine: String? = null
        private set
    private val frameReader = FrameReader()

    /** 收到的媒体字节累计（Annex-B 整包，含媒体头）——video_feedback 的 recv_bytes 来源。 */
    private var mediaBytes: Long = 0

    /**
     * 被控端回报的自适应目标（session.stats 的 target_*）：全 0 = 未启用。
     *
     * 读线程写、UI 线程读（会话面板的目标码率读数要用它）。
     */
    @Volatile
    var targets: SessionTargets = SessionTargets()
        private set

    /** 被控端上报的 QoS 五类计数（schema_rev 20 追加；未上报时 reported=false）。 */
    private var qos: SessionQos = SessionQos()

    /**
     * 收到的**非心跳**帧数（媒体 + 控制）。
     *
     * 存在的理由只有一个：SRP 等待期要能分辨"对端在正常说话"与"对端一声不响"。
     * 要求配对的宿主在握手完成前**不发任何业务消息**（host_runner 的顺序：先 RunHostHandshake，
     * 再想视频/输入）。空帧是保活，任何时刻都可能插进来，所以它不能算"对端说了话"——
     * 否则一次心跳就能把"该配对的握手"误判成"对端没开 --require-code"。
     */
    @Volatile
    private var framesReceived: Int = 0

    private val feedbackStop = AtomicBoolean(false)
    private var feedbackThread: Thread? = null
    private var feedbackLastAtMs: Long = 0
    private var feedbackLastBytes: Long = 0
    private var feedbackLastFrames: Long = 0
    private var feedbackLastLost: Long = 0
    private var feedbackLastPartial: Long = 0
    private var feedbackLastLate: Long = 0
    /** 最近一次收到**完整帧**的时刻（空闲时长的来源）。0 = 还没收到过。 */
    private var lastCompleteFrameAtMs: Long = 0
    private val pending = ArrayDeque<String>()

    /** 因 [pending] 超过 [PENDING_CAPACITY] 被丢掉的最旧消息条数（诊断用）。 */
    @Volatile
    var pendingDropped: Int = 0
        private set

    private fun enqueuePending(text: String) {
        if (pending.size >= PENDING_CAPACITY) {
            pending.removeFirst()
            pendingDropped += 1
        }
        pending.add(text)
    }

    /**
     * 桌面那一路的组帧器：**只收 stream_id=0**。
     *
     * 为什么流号要在这里拦住：摄像头是第二路流（`stream_id=1`，schema_rev 21），两路的
     * `frame_id` 各自从 0 起，而组帧器按 `frame_id` 索引分片。一个组装器收两路 = 同号帧互相
     * 吃分片：轻则整帧被判「片数突变」丢掉（画面卡），重则把摄像头的 NAL 拼进桌面帧（花屏）。
     */
    private val assembler = VideoFrameAssembler(acceptedStreams = setOf(STREAM_DESKTOP))

    /** 摄像头那一路的组帧器：**只收 stream_id=1**，与桌面那一路互不相干。 */
    private val cameraAssembler = VideoFrameAssembler(acceptedStreams = setOf(STREAM_CAMERA))

    /**
     * 「要不要向对端要一个 IDR」的判定与限频 —— **每一路一份**（NYCD-256）。
     *
     * 为什么不是一个窗口管两路：桌面与摄像头是两个编码器、两条独立参考链。共用一份时，
     * 一颗给桌面要的 IDR 会把摄像头那一次请求压掉（反之亦然），而这两颗谁也替不了谁 ——
     * 表现就是"摄像头开着、主控端为它要 IDR、请求被另一路的窗口吃掉、小窗永久黑"。
     * 每路各自 1s 的限频仍然成立：上行风暴的防线在**每一条流**上，不在两条流之间。
     */
    private val keyframeResync = KeyframeResync()
    private val cameraKeyframeResync = KeyframeResync()

    /**
     * 摄像头那一路的参数集缓存（**独立一份**，COL-264 家族的每流独立 CSD）。
     *
     * 为什么不能借桌面那份：两者的 SPS/PPS 完全不同（640x480 vs 桌面分辨率）。会话中途新
     * 建的摄像头解码器（换 Surface / 从控制页切到画面层）手上没有参考帧，给它一份桌面的
     * 参数集比不给更糟 —— 解码器会按错的尺寸/切分初始化。
     */
    private val cameraParameterSets = ParameterSetCache()

    init {
        assembler.onKeyframeDropped = { info -> onKeyframeDropped(info, STREAM_DESKTOP) }
        cameraAssembler.onKeyframeDropped = { info -> onKeyframeDropped(info, STREAM_CAMERA) }
    }

    /** 摄像头那一路缓存的参数集（裸 NAL）；还没有收到过就是 null。 */
    val cameraSets: ParameterSetCache.Sets? get() = cameraParameterSets.snapshot()

    /**
     * 摄像头这一路停下来了：把缓存的参数集清掉。
     *
     * 为什么停在流边界清：被控端下一次可能换分辨率/换设备，上一场那套 SPS 与新码流对不上，
     * 按它 configure 出来的解码器尺寸与切分都是错的 —— 与 `VideoReceivePath.release` 对桌面
     * 那一路同一条纪律（COL-264）。
     */
    fun resetCameraSets() {
        cameraParameterSets.reset()
    }

    /**
     * 两路关键帧被判越过时的统一处置：一行取证 + 限频要 IDR。
     *
     * 取证那行是给现场用的（"为什么丢"要靠这几个数分辨：换编码器 / 尾巴被吃 / 中间丢片）：
     * `keyframe_superseded stream=0 frame_id=182 by=190 missing=2/84 from=82 tail=true …`。
     *
     * 摄像头那一路也照样要 IDR（NYCD-256）：宿主自这一批起按 `stream_id` 分派请求
     * （`host_runner.cpp` 的 `SetKeyframeRequestHandler`），所以这一条换回来的就是**摄像头**
     * 编码器交出的那颗。改前宿主不分派，这里只能压着不发 —— 压着的结果是摄像头断链之后
     * 永久冻着等下一个 GOP。
     */
    private fun onKeyframeDropped(info: VideoFrameAssembler.Superseded, streamId: Int) {
        val relaunched = if (streamId == STREAM_CAMERA) {
            cameraAssembler.streamRelaunchCount
        } else {
            assembler.streamRelaunchCount
        }
        Log.i(
            TAG,
            "keyframe_superseded stream=$streamId frame_id=${info.frameId}" +
                " by=${info.byFrameId} missing=${info.missing}/${info.fragTotal}" +
                " from=${info.missingFrom} tail=${info.tailLoss}" +
                " age_ms=${info.ageMs} inflight=${info.inFlightFrames}" +
                " relaunched=$relaunched",
        )
        val resync = if (streamId == STREAM_CAMERA) cameraKeyframeResync else keyframeResync
        if (resync.onKeyframeDropped(SystemClock.elapsedRealtime())) {
            // 只丢了一帧、解码器还活着 → Gap：这条请求该受宿主的雪崩退避约束。
            sendKeyframeRequest("dropped", Msg.KEYFRAME_REASON_GAP, streamId)
        }
    }

    private var seq = 0L

    /**
     * 文本通道的独立序号。
     *
     * 必须与 [seq] **分开**：`session.text` 与 `session.input` 的 seq 在协议里各自
     * 单调。共用会让文本把输入的 seq 窗口推高，随后到达的输入被对端判 stale 丢弃
     * （表现为「打了字之后鼠标就不动了」，且极难复现）。
     */
    private var textSeq = 0L
    private val sentValue = AtomicInteger(0)

    // ---------- 写路径：单一写线程 + 有界队列（2026-12-02 真机 P0）----------
    //
    // 现场形态：`MainActivity.emitViewport()` 由主线程的 Handler 触发，一路同步写到 TLS socket，
    // Android 抛 NetworkOnMainThreadException 直接打死 App（logcat 栈顶 SessionClient.writeFrame）。
    // 只挪那一个调用点治不了根 —— 手势、滚轮、按键、锁屏、viewport **全都能从 UI 线程触发**，
    // 所以纪律放在写路径本身：任何线程都只能入队，只有 [writerThread] 能碰 socket。

    private val writeLock = ReentrantLock()
    private val frameQueued = writeLock.newCondition()
    private val queueSpace = writeLock.newCondition()
    private val writeQueue = ArrayDeque<QueuedFrame>()

    /** 写线程本体。volatile 是因为 [writeFrame] 的断言要在写线程上读它、测试也要读它。 */
    @Volatile
    private var writerThread: Thread? = null

    /** [close] 之后写路径是终态：不再接受任何帧（本仓库的 SessionClient 一连接一实例，从不复用）。 */
    private var writerClosed = false

    /** 写线程因异常退出时记下原因：之后所有入队立刻报错，而不是让调用方卡在满队列上。 */
    private var writerFailure: IOException? = null

    /** 被丢弃的输入帧数（队列满时按"丢最旧"腾位，或队列全是控制帧时丢掉自己）。 */
    @Volatile
    private var inputFramesDropped = 0

    /**
     * 控制帧入队的等待上限（测试会调小它来钉住超时语义）。
     *
     * 队列全是控制帧 = 写线程卡在 socket 上。控制帧**不能丢**（丢一条 `session.lock_screen`
     * 就是"用户以为锁上了、其实没锁"），所以只能等；但等不能没有头，否则 UI 线程会在这里
     * 静默卡到 ANR。超时按"通道已坏"报错，让调用方如实告诉用户。
     */
    internal var controlEnqueueTimeoutMs: Long = WRITE_CONTROL_TIMEOUT_MS

    /** 写线程（还没发过任何帧时为 null）。测试用它断言"写入发生在哪个线程"。 */
    val writerThreadRef: Thread? get() = writerThread

    /** 因队列满被丢弃的输入帧数。 */
    val droppedInputFrames: Int get() = inputFramesDropped

    /** 队列里当前待写的帧数（测试用来钉住"丢最旧"的精确语义）。 */
    internal val queuedFrames: Int get() = writeLock.withLock { writeQueue.size }

    /**
     * 队列元素的类别。本端只有一条写队列（一个 socket 一条写线程），所以"优先级"只能由
     * 入队规则表达：
     *
     *   * [INPUT] —— 人手动作，过期即无用：队列满时**挤掉最旧的自己人**，从不阻塞；
     *   * [CONTROL] —— 丢了就是"用户以为做了、其实没做"：队列满时挤掉一条输入，仍满才等；
     *   * [BULK] —— 文件块/结束包：**绝不挤掉任何东西**，队列满就拒收、由发送端下一拍重试。
     *     这一条是"传大文件不拖累输入"的落地点：文件块永远不可能把一条待发的输入挤掉。
     */
    private enum class FrameClass { INPUT, CONTROL, BULK }

    /** 队列元素：载荷 + 类别（决定满队列时的策略）+ 标签（只进断言与诊断文案）。 */
    private class QueuedFrame(val payload: ByteArray, val cls: FrameClass, val label: String)

    /**
     * 本端推算的「远端光标现在在哪」（归一化 0..10000）。
     *
     * 必须由**绝对定位**帧更新；相对位移帧（`dx/dy`）是增量、无法反解绝对位置，
     * 本端不追踪它——触摸板模式下这个值会越用越旧，但那**不影响正确性**：
     * 按键帧只是复述一个旧位置，host 侧 MouseButton 分支不为此定位（见
     * `input_pipeline.cpp` 与 [sendButtonPreservingCursor] 的说明）。
     * 反过来，若把它当成"要不要移动"的判据，旧值就会在一切切换后第一下点击时
     * 造成一次可见的跳动，所以 host 侧刻意不看它。
     */
    @Volatile private var cursorX = 5000
    @Volatile private var cursorY = 5000

    /** session.start 里的会话标识：被控端只当关联标识用，不参与路由判定。 */
    private val sessionLabel = "android-" + System.currentTimeMillis()

    // P2P 心跳：host 仅按收到的字节刷新存活判定（9s 静默即判死），空帧是合法心跳。
    private val heartbeatStop = AtomicBoolean(false)
    @Volatile private var heartbeatThread: Thread? = null

    /** 供测试断言心跳线程是否已停止/清空。 */
    val heartbeatThreadRef: Thread? get() = heartbeatThread

    val sentCount: Int get() = sentValue.get()
    var echoCount: Int = 0
        private set

    /** 已重组完成的完整视频帧数。 */
    var frameCount: Int = 0
        private set

    /** 实际协商到的 TLS 版本（"TLSv1.3" 或回退后的 "TLSv1.2"）；明文测试路径为 null。界面据此如实显示传输方式。 */
    var negotiatedProtocol: String? = null

    /**
     * 本端是否真的在 ClientHello 里设了 ALPN/SNI。明文调试路径恒为 false。
     *
     * 为什么要单独暴露：界面原来只读协商到的 ALPN，而它在我们这套架构里恒为 null
     * （muxd 只窥探 ClientHello 后原样转发，被控端从不回选）。结果就是用户明明走在隧道里，
     * 面板却写「未分流」。「本端发了什么」和「对端选了什么」是两件事，必须分开说。
     */
    var routeMetaSent: Boolean = false
        private set

    /** 握手内校验通过的叶子 SPKI pin（与配置一致）；明文路径为 null。 */
    var verifiedPin: String? = null
        private set

    /** 媒体帧回调（整帧 Annex-B + PTS），由解码线程消费；设置后收到完整帧即回调。 */
    var onFrame: ((VideoFrameAssembler.CompleteFrame) -> Unit)? = null

    /**
     * 摄像头那一路的完整帧（stream_id=1）。null = 这一版没有预览窗口，帧组好后丢弃。
     *
     * 为什么仍要回调而不是干脆不组帧：这两条流共用一条 TCP 通道，摄像头帧**必须**从桌面
     * 那一路里分出去（见 [assembler] 的注释），分出去之后至少要能被观察到 —— 界面上
     * 「相机 12/s」这个读数就是从这里来的。
     */
    var onCameraFrame: ((VideoFrameAssembler.CompleteFrame) -> Unit)? = null

    /**
     * 入站的一帧远端音频（schema_rev 24）：raw AAC + 序号 + 时长，已从 20 字节媒体头剥离。
     *
     * 为什么在 [dispatchFrame] 里就地分流、不进组帧器：音频帧永远只有一个分片
     * （64 kbps 下约 170 字节，远小于 1200 的 MTU）。判据是 kind=Audio + stream_id=3。
     */
    data class AudioPacket(val seq: Long, val aac: ByteArray, val durationMs: Int)

    /** 音频帧回调（读线程）。只投递给播放线程，别在这里解码/播放。 */
    @Volatile
    var onAudioPacket: ((AudioPacket) -> Unit)? = null

    /** 摄像头这一路收到的完整帧数（读数用；断开时清零）。 */
    @Volatile
    var cameraFrames: Long = 0
        private set

    /**
     * 入站的文件族消息（schema_rev 21）。在**读线程**上回调，只能做状态更新，别碰 UI。
     *
     * 与 session.stats / viewport_ack 同一条纪律：这些是**推送**，不是谁在等它。塞进
     * [pending] 会让它一直涨到下一次有人来取 —— 而文件会话里几乎没人取。
     */
    @Volatile
    var onFileMessage: ((FileInbound) -> Unit)? = null

    /**
     * 回调还没装上时到达的公告（只留**最后一条**）。
     *
     * 公告是幂等的状态而不是事件：补两条会让上层对同一条会话拨两次号，第二次必然撞
     * `FILE_CHANNEL_BUSY`。所以后一条覆盖前一条，补发一次就清掉。
     */
    private var pendingFileChannel: FileChannelMsg.Announce? = null

    /**
     * 被控端公布了独立文件通道（schema_rev 33）。
     *
     * 为什么单独一条回调而不是塞进 [onFileMessage]：这条消息**不在**文件族里（它没有
     * transfer_id），而且它要触发的是"另起一条连接"，与"一次传输的一部分"是两件事。
     *
     * 为什么装回调时要补发：宿主在 `srp_ok` 的**同一毫秒**把公告推下来，而本回调要到
     * `attachFileTransfer` 才装上 —— 那是在 `connect()` 返回之后。读线程在握手期间
     * （`srpHandshake` 的 `readFrameTimeout`）就会把它分派掉，于是 `onFileChannel?.invoke`
     * 静默落空。2026-12-22 真机实测：4/4 场会话宿主日志 `file_channel=ready` 打满、
     * `file_channel=connected` 零次，文件字节继续走画面那条通道，而界面上没有任何一处说过。
     */
    var onFileChannel: ((FileChannelMsg.Announce) -> Unit)? = null
        set(value) {
            field = value
            val pending = pendingFileChannel
            if (value != null && pending != null) {
                pendingFileChannel = null
                value(pending)
            }
        }

    /** 剪贴板三条（schema_rev 34）。延迟渲染：通知只带格式，内容要显式去拉。 */
    var onClipboardNotice: ((ClipboardMsg.Notice) -> Unit)? = null
    var onClipboardGet: ((ClipboardMsg.Get) -> Unit)? = null
    var onClipboardData: ((ClipboardMsg.Data) -> Unit)? = null

    /**
     * 服务端推送的就地回调（锁状态 / 输入回执 / 摄像头状态 / 麦克风状态 / 外放静音）。
     *
     * 为什么单独一条而不是继续走 [pending]：这五条是**推送**，不是谁在等回包；塞进队列
     * 只会让队列在没人取时一直涨（F-13）。回调在**读线程**上触发，实现方自己转 UI 线程。
     * 未安装时退回 [pending]，保证握手期间到达的推送不丢。
     */
    @Volatile
    var onPush: ((String) -> Unit)? = null

    /** 出站：剪贴板三条都走会话通道（内容小且突发，不值得为它开第二条连接）。 */
    fun sendClipboard(json: String): Boolean =
        enqueueFrame(json.toByteArray(StandardCharsets.UTF_8), FrameClass.CONTROL, "clipboard")

    /**
     * 另起一条文件通道连接需要的两样东西：地址与身份 pin。
     *
     * 为什么由 SessionClient 交出来而不是让调用方自己存一份：这两样是**这次会话**的
     * 传输口径（pin 决定 TLS 信任），调用方各存一份迟早与真正拨号用的那份分歧 ——
     * 而分歧的表现是"文件通道的 TLS 与画面那条不一样"，排查方向完全错。
     *
     * **不带配对码**：空 pin 的会话（身份只由配对码 SRP 认）不允许拨文件通道 ——
     * 那条连接协议上没有宿主身份证明（见 FileChannelTransport 的说明）。
     */
    data class FileChannelDial(val host: String, val pinHex: String?)

    fun fileChannelDial(): FileChannelDial = FileChannelDial(host, pinHex)

    /**
     * 文件管理器（schema_rev 30，NYCD-234）的应答：file_list 的目录页、file_get 的失败回包。
     * 同样在**读线程**上回调，只更新状态、别碰 UI。
     *
     * 为什么与 [onFileMessage] 分开：那六条是"一次传输的一部分"，这两条是"远端有什么"。
     * 合成一个会让目录刷新与传输进度共用一条通道，而它们的节流节奏完全不同。
     */
    @Volatile
    var onFileBrowse: ((FileBrowseMsg.Inbound) -> Unit)? = null

    /** 文件管理写操作（schema_rev 31）：mkdir/delete/move/rename 的远端应答与复制事件。 */
    @Volatile
    var onFileOps: ((FileOpsMsg.Inbound) -> Unit)? = null

    /**
     * 光标通道（schema_rev 26，NYCD-201）：高频位置。在**读线程**上回调，只更新状态，别碰 UI。
     *
     * 与 stats/viewport_ack 同一条纪律：这是**推送**，不是谁在等它。塞进 [pending] 会让它一直涨 ——
     * 一场会话里没有人调用 readEcho。
     */
    @Volatile
    var onCursor: ((CursorMsg.Cursor) -> Unit)? = null

    /** 光标形状位图（低频）。同样在读线程上。 */
    @Volatile
    var onCursorShape: ((CursorMsg.Shape) -> Unit)? = null

    /** 运行期回退（schema_rev 27）：被控端把指针切回烘焙 / 或明确说"本地画"。读线程。 */
    @Volatile
    var onCursorFallback: ((baked: Boolean, reason: String, lastSeq: Long) -> Unit)? = null

    /**
     * 被控端的 `session.start`（host → client）：这里只消费 `cursor_baked`。
     *
     * 为什么要单独一个回调：`cursor_baked` 回答的是「这个后端会不会把指针画进帧」，它决定
     * 本端画不画本地合成光标。烘焙着的时候再画一个 = 用户看到两个指针（§3.7 判据直接判失败）。
     * 缺省 true（没收到 START 的老被控端按"烘焙"处理）—— 那条路下画面里有指针，本端不画。
     */
    @Volatile
    var onSessionStart: ((Boolean) -> Unit)? = null

    /** 收到的光标消息条数（读数/验收用；断开时清零）。 */
    @Volatile
    var cursorRows: Long = 0
        private set

    /** 收到的光标形状条数。 */
    @Volatile
    var cursorShapes: Long = 0
        private set

    /** 声明支持光标通道并申请首个形状：`shape_id = 0` 是协商信号（见 protocol.toml 的 42..44）。 */
    fun requestCursorChannel() {
        sendRaw(CursorMsg.shapeRequest(0L), label = "cursor_shape_request")
    }

    /** 按 shape_id 申请重发一张形状（LRU 淘汰后再遇到时用）。 */
    fun requestCursorShape(shapeId: Long) {
        if (shapeId == 0L) return
        sendRaw(CursorMsg.shapeRequest(shapeId), label = "cursor_shape_request")
    }

    /** 分流一条完整帧：媒体包按**流号**喂各自的组帧器，JSON 进 pending。 */
    private fun dispatchFrame(frame: ByteArray) {
        if (frame.isNotEmpty()) framesReceived++
        if (MediaHeader.isMedia(frame)) {
            // 反馈口径与 native client_runner 一致：整包字节（含媒体头），不是解出来的载荷。
            mediaBytes += frame.size.toLong()
            // 音频（schema_rev 24）：自己的流号、自己的消费方，**不进**视频组帧器 ——
            // 组帧器只认 0/1 两路，喂进去只会被记成"未知流丢弃"，日志里凭空多出一堆丢帧。
            val header = MediaHeader.parse(frame)
            if (header != null && header.kind == MediaHeader.KIND_AUDIO) {
                if (header.streamId != MediaHeader.STREAM_AUDIO || header.fragTotal != 1) {
                    return  // 不是本端认识的音频包：丢掉，不冒充成视频帧
                }
                onAudioPacket?.invoke(
                    AudioPacket(
                        header.frameId,
                        frame.copyOfRange(MediaHeader.SIZE, frame.size),
                        header.durationMs,
                    ),
                )
                return
            }
            // 单调时钟：装配超时是纯粹的时间间隔问题，墙上时钟被 NTP 拨一下就成批误判。
            val now = SystemClock.elapsedRealtime()
            // 流号来自**这一片**的头：两路流的 frame_id 各自独立，混在一起就会互相吃分片。
            when (MediaHeader.parse(frame)?.streamId) {
                STREAM_CAMERA -> {
                    val complete = cameraAssembler.onPacket(frame, now) ?: return
                    cameraFrames++
                    // 参数集跟**这一路**走：中途新建的摄像头解码器要能自己 configure 出画面，
                    // 不许依赖对端在下一颗 IDR 里重发 SPS/PPS（COL-264 那套，NYCD-256）。
                    cameraParameterSets.observeAnnexB(complete.annexB)
                    onCameraFrame?.invoke(complete)
                }
                // 桌面流与「不认识的流号」都走桌面这一路：后者会被组装器按 droppedStream 计数，
                // 于是「用户看不到画面」时至少有一条读数说明是被丢的，而不是凭空少了。
                else -> {
                    val complete = assembler.onPacket(frame, now) ?: return
                    frameCount++
                    lastCompleteFrameAtMs = SystemClock.elapsedRealtime()
                    trackGapLost(complete.frameId)
                    onFrame?.invoke(complete)
                }
            }
        } else {
            // 控制消息是 UTF-8 JSON（首字节 '{'）；非媒体一律按字符串处理，保持既有 echo/SRP 口径。
            val text = String(frame, StandardCharsets.UTF_8)
            // session.stats 是每秒一条的**推送**，不是谁在等它。原来一律塞进 pending，
            // 而 pending 只在等回包时被取走 —— 一场没人回包的会话里它会一直涨。
            // 这里就地消费：更新自适应目标，不再入队。
            // 光标通道（schema_rev 26）：高频推送，就地消费（与 stats 同一条纪律）。
            if (consumeCursorIfAny(text)) return
            if (consumeStatsIfAny(text)) return
            // 与 stats 同一条纪律：ack 是**推送**，不是谁在等它。塞进 pending 会让它
            // 一直涨到下一场比赛没人来取。
            if (consumeViewportAckIfAny(text)) return
            if (dispatchFileManagerMessage(text)) return
            if (dispatchPushIfAny(text)) return
            enqueuePending(text)
        }
    }

    /**
     * 服务端推送（锁状态 / 输入回执 / 摄像头状态 / 麦克风状态 / 外放静音）就地消费。
     *
     * 判据与 native `protocol_dispatch.hpp` 对齐：
     *   * lock_state：action=LockState 且带 state
     *   * input_ack：带 host_recv_us（全协议唯一）
     *   * camera_state：state ∈ CameraStreamState 且无 action、无 sample_rate/audio_id
     *   * audio_state：带 sample_rate（全协议唯一）
     *   * host_audio_state：带 muted 且带 ok（全协议唯一）
     * 回调未装（握手期间）时退回 [pending]，保证不丢。
     */
    private fun dispatchPushIfAny(text: String): Boolean {
        if (!text.startsWith("{")) return false
        if (PUSH_CANDIDATE_KEYS.none { text.contains(it) }) return false
        val body = try {
            Json.parse(text) as? Map<*, *> ?: return false
        } catch (_: RuntimeException) {
            return false
        }
        if (!isPushBody(body)) return false
        val handler = onPush
        if (handler != null) handler(text) else enqueuePending(text)
        return true
    }

    private fun isPushBody(body: Map<*, *>): Boolean {
        if (body["muted"] != null && body["ok"] != null) return true
        if (body["sample_rate"] != null) return true
        if (body["host_recv_us"] != null) return true
        val action = body["action"] as? String
        if (action == Msg.CONTROL_LOCK_STATE && body["state"] != null) return true
        if (action != null || body["audio_id"] != null) return false
        val state = body["state"] as? String ?: return false
        return state in RemoteControlInbound.CAMERA_STATES
    }

    /**
     * 剪贴板三条（schema_rev 34）：判别按键集合，与 native `protocol_dispatch.hpp` 对齐。
     *
     * 必须在文件族之前判 —— `clipboard_data` 也带 seq/format，落到文件族会被当成不认识，
     * 表现是"对端一直在要内容，而内容永远到不了"。
     */
    private fun dispatchClipboardMessage(text: String): Boolean {
        if (!text.contains("formats") &&
            !(text.contains("\"seq\"") && text.contains("\"format\""))
        ) {
            return false
        }
        val body = try {
            Json.parse(text) as? Map<*, *>
        } catch (_: RuntimeException) {
            null
        } ?: return false
        return when (ClipboardMsg.classify(body)) {
            ClipboardMsg.CLIPBOARD -> {
                ClipboardMsg.parseNotice(body)?.let { onClipboardNotice?.invoke(it) }
                true
            }
            ClipboardMsg.CLIPBOARD_GET -> {
                ClipboardMsg.parseGet(body)?.let { onClipboardGet?.invoke(it) }
                true
            }
            ClipboardMsg.CLIPBOARD_DATA -> {
                ClipboardMsg.parseData(body)?.let { onClipboardData?.invoke(it) }
                true
            }
            else -> false
        }
    }

    /** 文件管理消息必须在 pending 之前消费，避免目录/操作/传输应答积入 echo 队列。 */
    internal fun dispatchFileManagerMessage(text: String): Boolean {
        // 独立文件通道的公告（schema_rev 33）：本族唯一带 expires_ms 的消息。
        // 必须在文件族之前判 —— 它没有 transfer_id，落到下面只会被当成"不认识"。
        if (dispatchClipboardMessage(text)) return true
        if (text.contains("expires_ms")) {
            val body = try {
                Json.parse(text) as? Map<*, *>
            } catch (_: RuntimeException) {
                null
            }
            val announce = body?.let { FileChannelMsg.parseAnnounce(it) }
            if (announce != null) {
                // 回调可能还没装上（公告在握手期间就到了）：存住，装上时补发。
                val handler = onFileChannel
                if (handler != null) handler(announce) else pendingFileChannel = announce
                return true
            }
        }
        if (text.contains("reply")) {
            val browse = FileBrowseMsg.parse(text)
            if (browse != null) {
                onFileBrowse?.invoke(browse)
                return true
            }
            val operation = FileOpsMsg.parse(text)
            if (operation != null) {
                onFileOps?.invoke(operation)
                return true
            }
        }
        if (text.contains("copy_id")) {
            val operation = FileOpsMsg.parse(text)
            if (operation != null) {
                onFileOps?.invoke(operation)
                return true
            }
        }
        if (text.contains("transfer_id")) {
            val file = FileMsg.parse(text)
            if (file != null) {
                onFileMessage?.invoke(file)
                return true
            }
        }
        return false
    }

    /**
     * 若 [text] 是一条 `session.stats`，更新自适应目标并返回 true（**不入队**）。
     *
     * 判据照抄 native `protocol_dispatch.hpp:IsStatsJson`：有 `fps` + `bitrate_kbps`，
     * 且没有 `kind` / `recv_bytes` / `applied` / `profile` / `session_id` / `role` ——
     * 少排任何一条都会互相吃：input_stats 也带 fps，session.config 也带 fps+bitrate_kbps。
     */
    /**
     * 若 [text] 是光标通道的两条服务端推送（`session.cursor` / `session.cursor_shape`），
     * 就地消费并返回 true（**不入队**）。
     *
     * 判据与 native 侧 `protocol_dispatch.hpp` 的 IsCursorJson / IsCursorShapeJson 逐条对应。
     * `session.start` **不在这里**：它承载 SRP 的 `proof_m2`，必须留给 [srpHandshake] 读
     * （见那里的 `cursor_baked` 一行）。
     */
    private fun consumeCursorIfAny(text: String): Boolean {
        if (!text.startsWith("{")) return false
        // 快筛：光标三条都带 pts_us / pixels / baked 之一，其余控制消息（输入回显等）在这里就出去。
        if (!text.contains("\"pts_us\"") && !text.contains("\"pixels\"") &&
            !text.contains("\"baked\"")
        ) {
            return false
        }
        val body = try {
            Json.parse(text) as? Map<*, *> ?: return false
        } catch (_: RuntimeException) {
            return false
        }
        // 必须在 cursor 之前判：fallback 带 baked+reason，cursor 只带 seq/pts_us。
        if (CursorMsg.isFallback(body)) {
            CursorMsg.parseFallback(body)?.let { (baked, reason, seq) ->
                onCursorFallback?.invoke(baked, reason, seq)
            }
            return true
        }
        if (CursorMsg.isShape(body)) {
            val shape = CursorMsg.parseShape(body) ?: return true  // 坏包：认领并丢掉，不冒充其它消息
            cursorShapes++
            onCursorShape?.invoke(shape)
            return true
        }
        if (CursorMsg.isCursor(body)) {
            val cursor = CursorMsg.parseCursor(body) ?: return true
            cursorRows++
            onCursor?.invoke(cursor)
            return true
        }
        return false
    }

    private fun consumeStatsIfAny(text: String): Boolean {
        // 快筛：没有 target_* 就不可能是 rev18 的自适应目标回报，不必解析。
        // 绝大多数控制消息（输入回显）走到这一行就返回。
        if (!text.startsWith("{") || !text.contains("\"target_kbps\"")) return false
        val body = try {
            Json.parse(text) as? Map<*, *> ?: return false
        } catch (_: RuntimeException) {
            return false // 解析不了的照旧入队，交给既有的 echo 路径去暴露问题
        }
        if (body["kind"] != null || body["recv_bytes"] != null || body["applied"] != null ||
            body["profile"] != null || body["session_id"] != null || body["role"] != null
        ) {
            return false
        }
        if (body["fps"] == null || body["bitrate_kbps"] == null) return false
        @Suppress("UNCHECKED_CAST")
        val statsBody = body as Map<String, Any?>
        targets = SessionTargets.fromStatsBody(statsBody)
        qos = SessionQos.fromStatsBody(statsBody)
        return true
    }

    /** 是否已经通过 SRP-6a 握手（null=未握手/无需握手，true=通过，false=不应出现）。 */
    var srpAuthenticated: Boolean? = null
        private set

    /**
     * 建立到被控端候选地址的连接（TLS 1.3 优先，失败回退 1.2 + pin 固定），并立即启动心跳
     * （含 SRP 握手等待期）。
     *
     * 有中继授权时先跑中继前导（[openTransport]），之后的 TLS 与 pin 校验**完全不变**：
     * 中继只搬字节，身份判据仍是"对端出示的证书链 pin 与配置一致"。
     *
     * 版本口径（NYCD-441，对齐桌面端 #217）：先只开 TLS 1.3；对端只支持 1.2（Win10 1809 宿主）
     * 时换一条新 TCP 用 TLS 1.2 重试一次。pin 不符时 `startHandshake` 抛 CertificateException
     * （消息里带 `TLS_PIN_MISMATCH`），上层照原样报给用户——**不重试、不降级**：重连不会让错的
     * pin 变对。中继票据是一次性的，重拨只会拿到 replay，所以中继那条路不重试。
     *
     * 三种组合（与 native `SessionTlsConfig` 同一条判据）：
     *   1. 有 pin          → TLS 1.3/1.2 + 严格比对叶子 SPKI；
     *   2. 没 pin 但有配对码 → TLS 1.3/1.2，**不钉身份**，身份由 SRP-6a 认；
     *   3. 两者都没有        → 明文（仅单测/联调；生产在 gate 处已被拒）。
     */
    fun connect() {
        val raw = openTransport()
        try {
            establish(raw, redial = redialFor())
        } catch (e: Exception) {
            // 洞打通了、但流上的 TLS 没成：**只有连接类失败**才允许换回 TCP 再试一次。
            // 身份类失败（pin 不符、身份变更、明文被拒）换路还会以同样方式失败，
            // 而"再试一次"会把「这台被控端的身份变了」洗成「UDP 偶发不通」（NYCD-34 的老病）。
            if (!viaUdpPunched || !SessionPath.isConnectivityFailure(e)) throw e
            udpFallbackLine = "path=udp_fallback stage=tls reason=tls_handshake detail=\"${e.javaClass.simpleName}: ${e.message}\""
            android.util.Log.w("nycdesk", udpFallbackLine.orEmpty())
            viaUdpPunched = false
            udpPunchRttMs = 0
            udpPathLine = null
            establish(openTcpTransport(relay), redial = if (relay == null) directRedial() else null)
        }
    }

    /**
     * 1.2 重试要换一条**新** TCP：握手失败后那条流已经不可复用。
     *
     * 中继票据一次性（重拨只会拿到 replay，把真原因盖掉），打洞那条路由 [connect] 既有的
     * UDP 回落改拨 TCP 后再在 TCP 上重试，所以这两条都返回 null。
     */
    private fun redialFor(): (() -> Socket)? = when {
        viaUdpPunched || viaRelay -> null
        else -> directRedial()
    }

    private fun directRedial(): () -> Socket = { openTcpTransport(null) }

    /** 拿到一条原始流之后的全部动作（明文/TLS + 保活），与"这条流从哪来"无关。 */
    private fun establish(raw: Socket, redial: (() -> Socket)? = null) {
        val pin = pinHex?.trim()?.takeIf { it.isNotEmpty() }
        val srp = pairingCode?.trim()?.takeIf { it.isNotEmpty() }
        if (pin == null && srp == null) {
            // 明文：只有单测的假 host 与 DevTrust 的联调模式会走到这里。生产由
            // SessionTransport.decide 在拨号前就拒掉「没 pin 也没码」——与 native 的
            // 「认证不能两头都空」同一条判据（加密但不认身份比明文更危险，因为它看起来安全）。
            socket = raw
            output = raw.getOutputStream()
            input = raw.getInputStream()
            startHeartbeat()
            startVideoFeedback()
            return
        }
        // 三种组合：有 pin → 钉身份；没 pin 有码 → 身份交给 SRP（tofu 管理器只做链与有效期
        // 检查，结论永远是 FIRST_USE 且不落盘，见 TlsPin.tofuTrustManagers 的说明）。
        val trust = if (pin != null) {
            TlsPin.pinOnlyTrustManagers(pin)
        } else {
            TlsPin.tofuTrustManagers(host, null) { }
        }
        val context = SSLContext.getInstance("TLS").apply {
            init(null, trust, null)
        }
        var currentRaw = raw
        var legacy = false
        while (true) {
            try {
                val ssl = handshake(currentRaw, context, legacy)
                negotiatedProtocol = ssl.session.protocol
                verifiedPin = TlsPin.pinOf(ssl.session.peerCertificates)
                socket = ssl
                output = ssl.outputStream
                input = ssl.inputStream
                break
            } catch (e: Exception) {
                runCatching { currentRaw.close() }
                if (legacy || redial == null || !TlsProtocolPolicy.shouldRetryWithTls12(e)) throw e
                android.util.Log.w(
                    "nycdesk",
                    "tls_fallback=1.2 stage=session reason=${e.javaClass.simpleName}: ${e.message}",
                )
                legacy = true
                currentRaw = redial()
            }
        }
        startHeartbeat()
        startVideoFeedback()
    }

    /** 在一条原始流上只开这一条路径的协议并握手；协商后再复核版本（1.3 路径拒绝降级）。 */
    private fun handshake(raw: Socket, context: SSLContext, legacy: Boolean): SSLSocket {
        val ssl = context.socketFactory.createSocket(raw, host, port, true) as SSLSocket
        try {
            TlsProtocolPolicy.applyProtocols(ssl, legacy)
            // ALPN 与 SNI 都必须在 startHandshake 之前设：ClientHello 一旦发出去就改不了了。
            val routePath = applySessionRoute(ssl)
            routeMetaSent = true
            if (routePath == ROUTE_UNAVAILABLE) {
                android.util.Log.w(
                    "nycdesk",
                    "session ALPN 未能设置（API ${Build.VERSION.SDK_INT}）：8443 只能靠 SNI 分流",
                )
            }
            ssl.startHandshake()
            val negotiated = ssl.session.protocol
            if (!TlsProtocolPolicy.verifyNegotiated(legacy, negotiated)) {
                throw TlsProtocolPolicy.TlsVersionMismatchException(
                    TlsProtocolPolicy.expectedProtocol(legacy),
                    negotiated,
                )
            }
            return ssl
        } catch (e: Exception) {
            runCatching { ssl.close() }
            throw e
        }
    }

    /**
     * 取一条"可以开始会话 TLS"的原始流。
     *
     * 两条路只差这一步：
     *   * 直连（[relay] == null）：TCP 到候选地址，立刻交给 TLS —— 与中继支持之前逐字节相同；
     *   * 中继：TCP 到中继地址，先跑完前导（票据 + 配对），拿回同一条流再交给 TLS。
     *
     * 为什么必须返回**同一条** socket 而不是"连两次"：中继按 (session_id, role) 把两条 TCP
     * 接起来，换一条连接等于换了一个配对槽，票据也已经用掉了。
     */
    private fun openTransport(): Socket = udpTransport() ?: openTcpTransport(relay)

    /**
     * 只建**传输**、不跑会话 TLS：给选路竞速用（[PathRace]）。
     *
     * 为什么把三段拆开（2026-12-07，NYCD-167）：竞速要的是"哪条腿先能跑字节"，而不是
     * "哪条腿先握完手" —— 两条腿同时握手会在被控端（单线程 accept 循环）上互相挡路。
     * 拆开之后，赢家再走 [establishOn]，会话 TLS / pin / SRP 与原来逐字节相同。
     */
    internal fun openLeg(leg: PathRace.Leg): Socket = when (leg) {
        PathRace.Leg.Direct -> openTcpTransport(null)
        PathRace.Leg.Relay -> openTcpTransport(
            relay ?: throw IOException("这次会话没有中继授权，不能走中继"),
        )
        PathRace.Leg.Punch -> udpTransport() ?: throw IOException(udpFallbackLine ?: "打洞没有打通")
    }

    /** 在已经拿到的原始流上完成会话 TLS（pin 校验）与保活；竞速赢家走这里。 */
    internal fun establishOn(raw: Socket, redial: (() -> Socket)? = null) = establish(raw, redial)

    /**
     * 把**另一条腿**上发生的打洞失败记到这条会话上。
     *
     * 为什么要搬：竞速里打洞跑在直连那个客户端实例上，赢的却可能是中继那条实例；
     * 不搬的话 `path=udp_fallback stage=… reason=…` 会随输家一起被丢掉，界面就只剩
     * "这次走了中继"而说不出"打洞为什么没成"（NYCD-166 那行正是用户唯一能给的信息）。
     */
    internal fun noteUdpFallback(line: String?) {
        if (udpFallbackLine == null) udpFallbackLine = line
    }

    private fun openTcpTransport(grant: RelayEndpoint?): Socket {
        if (grant != null) {
            // 候选链：广告地址 → 信令入口。只信广告地址的那一版在服务端广告全局 IPv6 时
            // 直接 NoRouteToHost，而同一秒里信令经入口端口是通的（2026-12-07 现场）。
            val skipped = mutableListOf<RelayTargets.Attempt>()
            val relayed = RelayPrelude.dialAll(
                grant,
                relayTargets,
                timeoutMs,
                onFailed = { attempt ->
                    skipped += attempt
                    android.util.Log.w(
                        "nycdesk",
                        "relay_try " + attempt.candidate.text() + " failed=" + attempt.failure,
                    )
                },
            )
            if (skipped.isNotEmpty()) {
                relayTriedLine = "relay=" + RelayTargets.describe(skipped)
            }
            viaRelay = true
            return relayed
        }
        val raw = Socket()
        // 缓冲在 connect **之前**设：接收窗与窗口扩大因子在握手时协商（见 [LinkTuning]）。
        LinkTuning.apply(raw)
        raw.connect(InetSocketAddress(host, port), connectTimeoutMs)
        raw.soTimeout = timeoutMs
        return raw
    }

    /**
     * 试打洞，成功就那条可靠流交给会话 TLS。
     *
     * 失败**不是错误**：它返回 null 让调用方走原有的直连/中继，只把原因留在 [udpFallbackLine]。
     * 这是"中继只兜底"的落地方式 —— 打洞能成就不该有任何一条包绕服务器。
     */
    private fun udpTransport(): Socket? {
        val offer = udpOffer ?: return null
        val outcome = try {
            P2pChannel.attempt(offer)
        } catch (e: Exception) {
            // 打洞阶段的异常（socket 建不出来、权限、地址解析）同样只是"这一路没成"。
            udpFallbackLine = "path=udp_fallback stage=stun reason=stun_failed detail=\"${e.javaClass.simpleName}: ${e.message}\""
            android.util.Log.w("nycdesk", udpFallbackLine.orEmpty())
            return null
        }
        return when (outcome) {
            is P2pChannel.Outcome.Punched -> {
                viaUdpPunched = true
                udpPunchRttMs = outcome.rttMs
                udpPathLine = outcome.line
                android.util.Log.i("nycdesk", outcome.line)
                outcome.socket
            }
            is P2pChannel.Outcome.Unavailable -> {
                udpFallbackLine = outcome.line
                android.util.Log.w("nycdesk", outcome.line)
                null
            }
        }
    }

    /**
     * 启动 P2P 保活心跳：每 intervalMs 写一条空帧（4 字节 `[0,0,0,0]`，无载荷）。
     * host 对空帧只 `++heartbeats_received`、不下交，且按收到的任意字节刷新链路存活判定，
     * 因此可阻止 9s 静默断链。心跳走**控制帧**队列（保活不能丢），由唯一的写线程落地，
     * 所以它既不会与输入帧交错成半帧，也不会自己在别的线程上写 socket。
     * 写失败/异常时静默停止——读线程会自然感知 EOF 上报，避免误导 UI。
     */
    fun startHeartbeat(intervalMs: Long = 2_000) {
        if (heartbeatThread != null) return
        heartbeatStop.set(false)
        val thread = Thread {
            try {
                while (!Thread.currentThread().isInterrupted && !heartbeatStop.get()) {
                    try {
                        Thread.sleep(intervalMs)
                    } catch (_: InterruptedException) {
                        break
                    }
                    if (heartbeatStop.get()) break
                    enqueue(EMPTY_FRAME_PAYLOAD, control = true, label = "heartbeat")
                }
            } catch (_: Exception) {
                // 心跳为尽力而为：写失败即静默退出，读线程会感知断链
            }
        }
        thread.name = "nycdesk-p2p-heartbeat"
        thread.isDaemon = true
        heartbeatThread = thread
        thread.start()
    }

    /**
     * 每秒把「本端实收」报给被控端（`session.video_feedback`，id=25，schema_rev 18）。
     *
     * 为什么必须在主控端而不是被控端自己算：被控端只知道自己**压了多少**，不知道链路上
     * 掉了多少。没有这条反馈，被控端只能按固定码率发（老客户端行为），弱网里就是"卡住"。
     *
     * 区间用**真实时长**（[SystemClock.elapsedRealtime] 差值）而不是写死 1000：主线程被
     * 解码/渲染拖慢时，写死 1000 会把"慢"算成"带宽低"，被控端于是降得比实际更低 ——
     * 这正是 native 侧踩过的坑（client_runner.cpp 那段注释）。
     *
     * 拿不到 RTT 时上报 0 = 未知（schema 明文规定不许当成 0ms）。
     */
    fun startVideoFeedback(intervalMs: Long = 1_000) {
        if (feedbackThread != null) return
        feedbackStop.set(false)
        feedbackLastAtMs = SystemClock.elapsedRealtime()
        feedbackLastBytes = mediaBytes
        feedbackLastFrames = frameCount.toLong()
        feedbackLastLost = lostCount()
        feedbackLastPartial = partialDropCount()
        feedbackLastLate = lateDroppedCount()
        val thread = Thread {
            try {
                while (!Thread.currentThread().isInterrupted && !feedbackStop.get()) {
                    try {
                        Thread.sleep(intervalMs)
                    } catch (_: InterruptedException) {
                        break
                    }
                    if (feedbackStop.get()) break
                    sendVideoFeedbackNow()
                }
            } catch (_: Exception) {
                // 反馈是尽力而为：写失败即静默退出，读线程会感知断链并上报。
            }
        }
        thread.name = "nycdesk-video-feedback"
        thread.isDaemon = true
        feedbackThread = thread
        thread.start()
    }

    /** 立即采一个区间样本并发出去（定时线程调用；单测也用它钉住 JSON 口径）。 */
    fun sendVideoFeedbackNow(): Boolean {
        val now = SystemClock.elapsedRealtime()
        val bytes = mediaBytes
        val frames = frameCount.toLong()
        val lost = lostCount()
        val partial = partialDropCount()
        val late = lateDroppedCount()
        val interval = (now - feedbackLastAtMs).coerceAtLeast(1L)
        val recvDelta = (frames - feedbackLastFrames).coerceAtLeast(0L)
        // 空闲时长 = 距上一整帧多久，上限就是本区间：窗口中间那段静默会被算进去，
        // 而"上一帧在窗口开头"这种情况已经由「距现在多久」覆盖了。一帧都没收到过 = 整个窗口。
        val idle = if (lastCompleteFrameAtMs == 0L) {
            interval
        } else {
            (now - lastCompleteFrameAtMs).coerceIn(0L, interval)
        }
        val feedback = Msg.videoFeedback(
            recvBytes = (bytes - feedbackLastBytes).coerceAtLeast(0L),
            intervalMs = interval,
            recvFrames = recvDelta,
            lostFrames = (lost - feedbackLastLost).coerceAtLeast(0L),
            rttMs = 0,
            idleMs = idle,
            partialFrameDrops = (partial - feedbackLastPartial).coerceAtLeast(0L),
            lateDropped = (late - feedbackLastLate).coerceAtLeast(0L),
        )
        feedbackLastAtMs = now
        feedbackLastBytes = bytes
        feedbackLastFrames = frames
        feedbackLastLost = lost
        feedbackLastPartial = partial
        feedbackLastLate = late
        return try {
            sendRaw(feedback, label = "video_feedback")
            true
        } catch (_: Exception) {
            false
        }
    }

    /**
     * 真正算「链路丢帧」的数：组帧静默超时 + 分片错配（已经开始、没收完）。
     *
     * 以前这里是组帧器四类之和 —— 其中 `stream`（未知流）根本不该收、`overflow`
     * （在飞预算溢出）是本端主动丢的残帧。把它们算成链路丢包，被控端就会为一个不存在
     * 的拥塞一路降码率：这正是用户报的「静止桌面自动变糊」的来源之一。
     */
    private fun lostCount(): Long = gapLost

    /** 开始收但没收完（组帧静默超时 / 分片错配）：慢，不是丢。 */
    private fun lateDroppedCount(): Long =
        (assembler.droppedTimeoutCount + assembler.droppedMismatchCount).toLong()

    /** 本端主动丢弃的残帧数（在飞预算溢出）—— 是接收侧策略，不是链路丢包。 */
    private fun partialDropCount(): Long = assembler.droppedOverflowCount.toLong()

    /** 序号跳空累计（真丢）：只在"收到后继帧、看到跳号"时增长。 */
    private var gapLost: Long = 0
    private var lastFrameId: Long = -1

    /**
     * 记录一次序号跳空（2026-12-01 P0：丢包判据重做）。
     *
     * 只有"收到了 12 号、上一帧是 9 号"这种事实才说明中间两帧真的没到。空闲期没有后继帧、
     * 序号不跳，于是静止桌面不产生任何 loss 事件 —— 旧口径按本端时钟推算"这一秒该收多少帧"，
     * 而本端根本不知道发送端打算发几帧。
     *
     * 跳得超过 [MAX_PLAUSIBLE_GAP] 就当不连续（重连/换源重新计数），不当丢包：把几万帧的
     * 跳变记成"丢了"会让被控端把码率一路按到地板，而它其实什么都没发生。
     */
    private fun trackGapLost(frameId: Long) {
        if (lastFrameId >= 0 && frameId > lastFrameId + 1) {
            val gap = frameId - lastFrameId - 1
            if (gap <= MAX_PLAUSIBLE_GAP) gapLost += gap
        }
        lastFrameId = frameId
    }

    companion object {
        /**
         * 配对码日志的出口（R-13）。单测把它换成捕获器，用来断言「成功路径不打指纹」——
         * 而指纹的判定必须走真实握手，否则测的只是拼接字符串。
         */
        internal var srpCodeLogSink: (String) -> Unit = { line -> Log.i(TAG, line) }
        /** 流号（schema_rev 21 的 media header）：0 = 桌面，1 = 摄像头。两路各自独立组帧。 */
        const val STREAM_DESKTOP = 0
        const val STREAM_CAMERA = 1

        /**
         * 「配对码握手还没开始，对端就先发了业务帧」的稳定标记（R-12）。
         *
         * 它要一路走到界面：这既不是"码错了"也不是"超时"，用户下一步该做的是确认连的是
         * 自己的机器、以及把被控端升级到当前版本。分类散在 Activity 与 DirectLink 两处，
         * 所以标记只能有一份定义。
         */
        const val SRP_DOWNGRADE = "SRP_DOWNGRADE"

        /** 序号跳空的"不合理"阈值：300 帧 ≈ 10 秒 @30fps，远大于真实抖动、远小于重连跳变。 */
        private const val MAX_PLAUSIBLE_GAP = 300L
        /** 空载荷：Framing.appendFrame 后恰好 4 字节 [0,0,0,0]。 */
        private val EMPTY_FRAME_PAYLOAD = ByteArray(0)

        /**
         * 会话通道的 ALPN 标识。8443 上的 muxd 按 TLS ClientHello 分流：命中这个标识走
         * SSH 反向隧道到被控端，否则交给信令。**信令通道绝不能带它**——带上了会被分到隧道
         * 后端，握手在对面直接失败，而表现只是「连不上」。
         */
        const val ALPN_SESSION = "nycdesk/session"

        /**
         * 会话通道的 SNI。与 ALPN 是**两条独立的分流通道**，muxd 任一命中即走隧道。
         *
         * 之所以两条都要：`SSLParameters.applicationProtocols` 只有 API 29+ 才真的发送，
         * 24–28 上它只写不发（Conscrypt 那时只有隐藏的 `setAlpnProtocols`，P+ 的 hidden API
         * 限制还会把反射挡掉——真机上实测就是 `alpn=[]`）。SNI 走的是 API 24+ 的公开属性，
         * 不受这个限制。
         *
         * SNI 只是 ClientHello 里的一个字段，**不需要 DNS 能解析**，也不参与证书校验
         * （我们连的是 IP，校验靠 [TlsPin] 的 pin 固定）。所以它可以是纯约定值。
         */
        const val SNI_TUNNEL_HOST = "nycdesk-tunnel.local"

        /** [applySessionRoute] 的返回值：ALPN 这条没设上（SNI 可能仍然生效）。 */
        const val ROUTE_UNAVAILABLE = "unavailable"

        /**
         * 握手前给会话连接打上 SNI + ALPN，返回实际生效的路径（打进日志与界面）。
         *
         * 顺序与失败处理都只有一条原则：**两条通道路径尽量都设上，任何一条设不上都不许影响握手**——
         * 因为握手本身是另一件事（pin 校验 + TLS 1.3），它不该被分流元数据拖死。
         * 真正「有没有分流成功」由握手后的 [negotiatedAlpnOf] 自证，不由这里猜。
         */
        internal fun applySessionRoute(ssl: SSLSocket): String {
            val params = ssl.sslParameters ?: SSLParameters()
            params.applicationProtocols = arrayOf(ALPN_SESSION)
            params.serverNames = listOf<SNIServerName>(SNIHostName(SNI_TUNNEL_HOST))
            ssl.sslParameters = params
            // minSdk = 24（app/build.gradle.kts），`serverNames` 恰好是 API 24 起可用，
            // 所以这里没有「低于 24 用反射」的分支——那会是一段永远执行不到的代码。
            if (Build.VERSION.SDK_INT >= 29) return "sslParameters"
            return try {
                ssl.javaClass.getMethod("setAlpnProtocols", ByteArray::class.java)
                    .invoke(ssl, ALPN_SESSION.toByteArray(StandardCharsets.US_ASCII))
                "reflection"
            } catch (e: Exception) {
                ROUTE_UNAVAILABLE
            }
        }

        /**
         * 握手后**实际协商到的** ALPN；null = 对面没选中（也就是这条连接没被分流）。
         *
         * 这是唯一能自证「分流生效了」的信号：设进去的参数可能是只写不发的。
         * API 29+ 用公开的 `SSLSocket.applicationProtocol`；24–28 反射 `getAlpnSelectedProtocol`
         * （读比写容易过 hidden API 限制，但失败仍按「没协商到」处理，不猜）。
         */
        internal fun negotiatedAlpnOf(ssl: SSLSocket): String? {
            if (Build.VERSION.SDK_INT >= 29) {
                val negotiated = try {
                    ssl.applicationProtocol
                } catch (e: Exception) {
                    null
                }
                return negotiated?.takeIf { it.isNotEmpty() }
            }
            return try {
                val bytes = ssl.javaClass.getMethod("getAlpnSelectedProtocol").invoke(ssl) as ByteArray?
                bytes?.let { String(it, StandardCharsets.US_ASCII).takeIf { name -> name.isNotEmpty() } }
            } catch (e: Exception) {
                null
            }
        }
    }

    /**
     * 唯一的 socket 写入口：**只允许写线程调用**。
     *
     * 这条断言就是"不可能再犯"的那道闸。以前写在这里的只有 `synchronized(sendLock)`——
     * 它保证帧不交错，但**不关心是谁在写**，于是主线程拿着锁照样能同步写 TLS socket，
     * 在真机上被 StrictMode 变成一次闪退。现在任何非写线程的调用会立刻
     * `IllegalStateException`，并带上帧标签、调用线程名与栈顶几帧——下一次有人绕开队列
     * 时，崩在开发机上、带着调用点，而不是崩在用户的手机上。
     */
    private fun writeFrame(payload: ByteArray, label: String) {
        val self = Thread.currentThread()
        val writer = writerThread
        check(self === writer) {
            val where = self.stackTrace.take(4)
                .joinToString(" <- ") { "${it.className}.${it.methodName}:${it.lineNumber}" }
            "writeFrame 只允许在写线程上执行：帧=$label 调用线程=${self.name} " +
                "写线程=${writer?.name ?: "未启动"} 调用栈=$where"
        }
        val out = output ?: throw IOException("输入通道未连接")
        val framed = Framing.appendFrame(payload)
        out.write(framed)
        out.flush()
        trackLinkRate(framed.size)
    }

    /**
     * 发送口速率估计（字节/秒），按 250ms 的滑窗刷新。
     *
     * 存在的理由只有一个：文件块的大小要跟着带宽变。固定 64 KB 的块在 24 KB/s 的链路上
     * 要占住发送口 2.7 秒，输入在这段时间里一条都出不去 —— 让路粒度必须以**时间**为单位，
     * 而时间只能由实测速率折算出来。窗口取 250ms：比一次 RTT 大一个量级，抖动不至于把
     * 块切到最小。
     */
    private fun trackLinkRate(framedBytes: Int) {
        val now = SystemClock.elapsedRealtime()
        if (rateWindowStartMs == 0L) {
            rateWindowStartMs = now
            rateWindowBytes = 0L
            return
        }
        rateWindowBytes += framedBytes.toLong()
        val span = now - rateWindowStartMs
        if (span < RATE_WINDOW_MS) return
        if (span > 0L) rateBytesPerSecond = rateWindowBytes * 1000L / span
        rateWindowStartMs = now
        rateWindowBytes = 0L
    }

    private var rateWindowStartMs: Long = 0L
    private var rateWindowBytes: Long = 0L

    @Volatile
    private var rateBytesPerSecond: Long = 0L

    /**
     * 入队一条帧；**调用方可以是任意线程**，包括 UI 线程。
     *
     * 两种策略按"过期即无用"和"必须送到"分开，不搞一刀切：
     *
     *   * **输入**（鼠标/按键/文本）：人手的动作过期就是垃圾，队列满时**丢最旧的那条输入**；
     *     队列里全是控制帧时干脆丢掉自己。任何情况下都不阻塞调用线程——UI 线程绝不为
     *     "一条过期的鼠标移动"排队等 socket。
     *   * **控制**（viewport / 会话 / SRP / 锁屏 / 心跳 / 视频反馈）：丢一条就是"用户以为
     *     做了、其实没做"（锁屏没锁上、viewport 换了但画面还按旧裁剪发），所以控制帧
     *     **有优先权**：队列满时先挤掉最旧的一条输入；连输入都没有（= 写线程真卡在 socket
     *     上）才等，等到 [controlEnqueueTimeoutMs] 就按"通道已坏"报错，绝不静默丢。
     *
     * **链路已死时（已 close / 写线程已异常退出）两类帧的出路不同**，这是同一条纪律的另一半：
     *
     *   * 输入帧**静默丢弃**。一次鼠标移动/按键落到死连接上没有任何语义，而链路真的断了，
     *     读循环会立刻感知并结束会话——用户不会因此不知道发生了什么。抛出去只会让一次
     *     收尾途中的手势把 App 打死在 UI 线程上（`emitViewport`/`sendPoint` 这些调用点
     *     没有、也不该有统一的异常出口）。
     *   * 控制帧**照旧抛 `IOException`**。丢一条就是"用户以为锁上了、其实没锁"，必须让
     *     调用方看见；`MainActivity` 那几处因此统一走 `sendControl {}`，catch 之后显示
     *     错误并结束会话。
     *
     * 顺序性：单一队列 + 单一线程写，FIFO 与以前"抢同一把锁"的效果一致（以前也是按抢锁
     * 顺序落地），不会出现同一批帧的先后被重排成对端判 stale 的样子。
     *
     * @return true = 已入队；false = 输入帧被丢弃（队列满或链路已死）。控制帧要么入队，
     *   要么抛 `IOException`，不存在"悄悄没了"。
     */
    private fun enqueue(payload: ByteArray, control: Boolean, label: String): Boolean =
        enqueueFrame(payload, if (control) FrameClass.CONTROL else FrameClass.INPUT, label)

    /**
     * 文件块/结束包入队：**大宗类别**，队列满即拒收（返回 false），由发送端下一拍重试。
     *
     * 为什么不抛异常、也不等：这两种做法的代价都落在会话循环上，而文件传输是唯一
     * "可以晚一点"的流量。拒收 + 重试让背压回到发送端自己的节拍里，输入与视频完全不受影响。
     */
    internal fun queueFileFrame(json: String): Boolean =
        enqueueFrame(json.toByteArray(StandardCharsets.UTF_8), FrameClass.BULK, "file")

    /**
     * 文件族的可靠帧（offer / reject / cancel）：丢了就没有第二次，按控制帧走。
     *
     * @throws IOException 会话已关闭或写通道已断开。
     */
    @Throws(IOException::class)
    internal fun sendFileControl(json: String) {
        enqueueFrame(json.toByteArray(StandardCharsets.UTF_8), FrameClass.CONTROL, "file:control")
    }

    /** 有没有输入帧在排队（文件发送端据此让路）。 */
    val inputFramesPending: Boolean
        get() = writeLock.withLock { writeQueue.any { it.cls == FrameClass.INPUT } }

    /** 发送口对链路速率的估计（字节/秒）：文件块大小据它折成约 50ms 的字节数。0 = 还不知道。 */
    val linkBytesPerSecond: Long get() = rateBytesPerSecond

    private fun enqueueFrame(payload: ByteArray, cls: FrameClass, label: String): Boolean {
        writeLock.lock()
        try {
            if (writerClosed || writerFailure != null) {
                when (cls) {
                    FrameClass.INPUT -> {
                        inputFramesDropped++
                        return false
                    }
                    // 链路已死：文件块没有任何语义，静默拒收；发送端由入站断链感知结局。
                    FrameClass.BULK -> return false
                    FrameClass.CONTROL -> throw IOException(if (writerClosed) {
                        "会话已关闭，未发送 $label"
                    } else {
                        "会话写通道已断开（${writerFailure?.message}），未发送 $label"
                    })
                }
            }
            ensureWriterLocked()
            if (writeQueue.size >= WRITE_QUEUE_CAPACITY && !evictOldestInputLocked(cls)) {
                when (cls) {
                    FrameClass.INPUT -> {
                        inputFramesDropped++
                        return false
                    }
                    FrameClass.BULK -> return false
                    FrameClass.CONTROL -> {
                        if (!awaitQueueSpaceLocked()) {
                            throw IOException("写队列拥塞（$WRITE_QUEUE_CAPACITY 帧全是控制帧），$label 未发送")
                        }
                        if (writerClosed) throw IOException("会话已关闭，未发送 $label")
                    }
                }
            }
            writeQueue.addLast(QueuedFrame(payload, cls, label))
            frameQueued.signal()
            return true
        } finally {
            writeLock.unlock()
        }
    }

    /** 写线程按需启动：第一次入队时才建，没发过任何帧的会话（单测里很常见）不占线程。 */
    private fun ensureWriterLocked() {
        if (writerThread != null) return
        val thread = Thread({ writerLoop() }, WRITE_THREAD_NAME)
        thread.isDaemon = true
        writerThread = thread
        thread.start()
    }

    /**
     * 写线程主体：取帧 → 写 socket，直到 [close] 或一次写失败。
     *
     * 取帧与写**分开持锁**：写 socket 可能阻塞（对端零窗口、链路半死），持锁写会让所有
     * 入队方陪着一起卡住——那样"有界队列"就退化成"所有人排队等 socket"，UI 线程照样会 ANR。
     */
    private fun writerLoop() {
        while (true) {
            val frame = writeLock.withLock {
                var interrupted = false
                while (writeQueue.isEmpty() && !writerClosed && !interrupted) {
                    try {
                        frameQueued.await()
                    } catch (_: InterruptedException) {
                        // close() 会同时置 writerClosed，回到循环顶部重新判；单独一次中断不当作关闭。
                        interrupted = true
                    }
                }
                if (writeQueue.isEmpty()) {
                    null
                } else {
                    writeQueue.pollFirst().also { queueSpace.signal() }
                }
            } ?: break
            try {
                writeFrame(frame.payload, frame.label)
            } catch (e: Exception) {
                failWrite(e)
                break
            }
        }
    }

    /**
     * 写线程因异常退出：记下原因并唤醒所有等空位的人。
     *
     * 不在这里抛给谁——写线程没有调用方。之后每次入队都直接报"通道已断开"，
     * 这样 UI 线程拿到的是一个立刻返回的 IOException，而不是一条永远排不进去的队列。
     */
    private fun failWrite(e: Exception) {
        val failure = e as? IOException ?: IOException("写线程异常：${e.message}", e)
        writeLock.withLock {
            writerFailure = failure
            writeQueue.clear()
            queueSpace.signalAll()
        }
        Log.w(TAG, "写线程退出：${e.javaClass.simpleName} ${e.message}")
    }

    /**
     * 队列满时挤掉最旧的一条**输入**帧；队列里全是控制帧则返回 false（控制帧不丢）。
     *
     * 大宗帧（[FrameClass.BULK]）**不参与**挤人：文件块把一条待发的输入挤掉，等于用
     * "一份可以晚点的数据"推迟"用户的手指"，方向正好反了。
     */
    private fun evictOldestInputLocked(cls: FrameClass): Boolean {
        if (cls == FrameClass.BULK) return false
        val it = writeQueue.iterator()
        while (it.hasNext()) {
            if (it.next().cls == FrameClass.INPUT) {
                it.remove()
                inputFramesDropped++
                return true
            }
        }
        return false
    }

    /** 等队列出现空位，最多 [controlEnqueueTimeoutMs]。返回 false = 等超时（通道已坏）。 */
    private fun awaitQueueSpaceLocked(): Boolean {
        val deadline = System.nanoTime() + controlEnqueueTimeoutMs * 1_000_000L
        while (writeQueue.size >= WRITE_QUEUE_CAPACITY && !writerClosed) {
            val left = deadline - System.nanoTime()
            if (left <= 0L) return false
            try {
                queueSpace.awaitNanos(left)
            } catch (_: InterruptedException) {
                Thread.currentThread().interrupt()
                return false
            }
        }
        return true
    }

    /**
     * 目标显示器（0 = 主屏）。每条输入的 `display_id` 都取它。
     *
     * 为什么是会话级状态而不是每个调用点传参：坐标归一化是**相对一块屏**的，一次会话里
     * 同一时刻只可能看着一块屏。让采集板、按键、滚轮各自传一个 id，迟早出现「移动在副屏、
     * 点击在主屏」这种只有多屏机器上才现形的错位。
     */
    @Volatile var displayId: Int = 0

    /** ack 到达回调（在收包线程上执行，只能做状态更新，别碰 UI）。 */
    @Volatile
    var onViewportAck: ((ViewportAck) -> Unit)? = null

    /**
     * 上报可视区（`session.viewport`，id=32）。几何解析后的值进来，这里只负责发。
     *
     * 不发 envelope：session 消息是裸 JSON（与 `session.input` / `session.video_feedback`
     * 同一口径），包一层 {id,body} 会被被控端当未知消息丢掉。
     */
    fun sendViewport(
        left: Int,
        top: Int,
        width: Int,
        height: Int,
        devicePxWidth: Int,
        devicePxHeight: Int,
        scale: Double,
    ) {
        if (width <= 0 || height <= 0) return
        sendRaw(
            Msg.viewport(
                seq = ++viewportSeq,
                left = left,
                top = top,
                width = width,
                height = height,
                devicePxWidth = devicePxWidth,
                devicePxHeight = devicePxHeight,
                scale = scale,
            ),
            label = "viewport",
        )
    }

    private var viewportSeq: Long = 0

    /**
     * 移动事件的合并队列（NYCD-158 第 4 条）。
     *
     * 为什么在客户端这一层合并：中继路径一个来回 894 ms，手指每秒几十个事件，每一帧都排队
     * 只会让光标"追手指"。中间坐标对结果没有影响，被控端最终只按最后一条定位。
     * 非移动帧（按下/抬起/滚轮/键盘/滚轮）走前先 flush，所以拖拽与点击的顺序一条都不会乱。
     */
    private val inputCoalescer = InputCoalescer()

    /**
     * 「同位快速二连按」判定（DESK-05）：双击的第二下只发按键帧、不发定位帧，
     * 让 Windows 在第一下的确切位置上看到连续 down…down，合成双击。
     */
    private val doubleTapFramer = DoubleTapFramer()

    /**
     * 若 [text] 是一条 `session.viewport_ack`，更新状态并返回 true（**不入队**）。
     *
     * 判据与 native `protocol_dispatch.hpp:IsViewportAckJson` 同一份：有 crop_x + out_width、
     * 没有 kind、没有 left。ack 带 `reason`，而会话层把"有 reason"当 bye 判据之一 ——
     * 这里也一样，必须先认出来，否则一条 ack 会被当结束会话。
     */
    private fun consumeViewportAckIfAny(text: String): Boolean {
        if (!text.startsWith("{") || !text.contains("\"crop_x\"")) return false
        val body = try {
            Json.parse(text) as? Map<*, *> ?: return false
        } catch (_: RuntimeException) {
            return false
        }
        if (body["kind"] != null || body["left"] != null) return false
        val cropX = (body["crop_x"] as? Number)?.toInt() ?: return false
        val outWidth = (body["out_width"] as? Number)?.toInt() ?: return false
        val ack = ViewportAck(
            seq = (body["seq"] as? Number)?.toLong() ?: 0L,
            sourceWidth = (body["source_width"] as? Number)?.toInt() ?: 0,
            sourceHeight = (body["source_height"] as? Number)?.toInt() ?: 0,
            cropX = cropX,
            cropY = (body["crop_y"] as? Number)?.toInt() ?: 0,
            cropWidth = (body["crop_w"] as? Number)?.toInt() ?: 0,
            cropHeight = (body["crop_h"] as? Number)?.toInt() ?: 0,
            outWidth = outWidth,
            outHeight = (body["out_height"] as? Number)?.toInt() ?: 0,
            reason = (body["reason"] as? String) ?: "Normal",
        )
        onViewportAck?.invoke(ack)
        return true
    }

    /** 发送绝对坐标 MouseMove（x_norm/y_norm 已由 InputMapper 归一化）。 */
    fun sendPoint(point: NormalizedPoint): Unit {
        rememberCursor(point)
        inputCoalescer.submitMove(Msg.mouseMove(++seq, point, displayId))
        drainCoalescedMoves()
    }

    /**
     * 把待发的移动交出去（写队列满时**保留**最新那条，下一拍重试 —— 不产生第二条、也不丢）。
     * 发送侧不等回显：等价于"每拍最多一条移动在路上"，这正是用户要的"最新位置优先"。
     */
    private fun drainCoalescedMoves() {
        inputCoalescer.drain { frame -> sendInputMaybe(frame) }
    }

    /** 非移动输入帧之前先让移动让路：保证「按下/抬起/滚轮/键盘」不会越过它前面的定位帧。 */
    private fun flushPendingMoves() {
        inputCoalescer.flush { frame -> sendInputMaybe(frame) }
    }

    /** 记下「远端光标已被这条绝对定位帧挪到哪」，后续按键帧复述它。 */
    private fun rememberCursor(point: NormalizedPoint) {
        cursorX = point.x
        cursorY = point.y
    }

    /** 发送 ReleaseAll（抬起/释放所有按键），仍带 x_norm/y_norm 必填字段。 */
    fun sendRelease() {
        flushPendingMoves()
        send(Msg.releaseAll(++seq))
    }

    /**
     * 在 [point] 处点击（button 取 Msg.BUTTON_* 口径）：**按下先绝对定位，再按键；抬起只发按键**。
     *
     * 为什么按下不能只发按键帧：宿主不读按钮帧的坐标（`input_pipeline.cpp:113-126`），
     * 只认上一条 `MouseMove`。历史实现让「落点未变」跳过定位帧（`PointerMotion.absolutePosition`
     * 的同级抑制），于是人手一动物理鼠标，下一次点击就落在人手那一点 —— 用户看到的是
     * 「点了没落在我点的地方」。这里无条件补上定位帧：一次点击多一条约 120 字节的帧，
     * 换「点哪落哪」这条承诺成立。
     *
     * 为什么抬起**不带**定位帧：落点已由按下帧（或此后的移动流）声明，抬起帧自带的定位帧
     * 除了在两次 down 之间插入 move、把 Windows 的双击判定拆散（DESK-05）之外没有任何作用。
     *
     * 双击的第二下（[fromDoubleTap] 由手势层标注，或 [doubleTapFramer] 判定的同位快速
     * 二连按）：只发按键帧、不发定位帧，并丢弃夹在两次按下之间的并合移动帧 —— 那段
     * 「移动」就是手抖本身，发出去光标就离开第一下的位置，Windows 不再认双击。
     */
    fun sendClick(point: NormalizedPoint, button: String, down: Boolean, fromDoubleTap: Boolean = false) {
        if (down && doubleTapFramer.onDown(button, point, SystemClock.elapsedRealtime(), fromDoubleTap)) {
            inputCoalescer.discardPendingMove()
            send(Msg.mouseButton(++seq, point, button, true, displayId))
            return
        }
        flushPendingMoves()
        if (!down) {
            // 抬起：定位帧由按下帧承担（见上），这里只发按键帧本身。
            send(Msg.mouseButton(++seq, point, button, false, displayId))
            return
        }
        rememberCursor(point)
        val frames = Msg.clickFrames(seq + 1, point, button, true, displayId)
        seq += frames.size
        for (frame in frames) send(frame)
    }

    /** 发送滚轮（wheel 为 120 的整数倍）。 */
    fun sendWheel(wheel: Int, point: NormalizedPoint? = null): Unit {
        if (point != null) rememberCursor(point)
        send(Msg.mouseWheel(++seq, wheel, point, displayId))
    }

    /**
     * 横向滚轮（schema_rev 11）：正 = 内容右移，与手指方向一致。
     *
     * 与 [sendWheel] 各占一条：协议里 wheel 与 hwheel 是两个字段，一帧只能表达一个轴
     * （宿主对两轴同时非零按非法帧拒收）。
     */
    fun sendHWheel(hwheel: Int, point: NormalizedPoint? = null): Unit {
        if (point != null) rememberCursor(point)
        send(Msg.mouseHWheel(++seq, hwheel, point, displayId))
    }

    /**
     * 切到 [id] 这块屏：改本端输入的 display_id，并发一条 session.start 让被控端把采集
     * 目标换过去。
     *
     * 顺序不能反：先发 START 再改本端 id，两者之间到达的输入仍落在旧屏（与画面一致）；
     * 反过来则会出现「点击已经按新屏解释、画面还是旧屏」的瞬间错位。
     *
     * 被控端切不过去时会回 `session.error`（CAPTURE_FAILED）并保持原采集目标——本端
     * 不知道这件事也能继续用（坐标仍落在被控端实际采集的那块屏上），所以这里不等待应答。
     */
    fun requestDisplay(id: Int) {
        sendRaw(Msg.start(sessionLabel, id), label = "session.start")
        displayId = id
    }

    /** 发送相对移动（dx/dy 相对位移）。 */
    fun sendRelative(dx: Int, dy: Int) {
        flushPendingMoves()
        send(Msg.mouseRelative(++seq, dx, dy))
    }

    /**
     * 请求宿主立刻发一个关键帧。
     *
     * 用途只有一个：切后台回来、Surface 被系统回收之后，新解码器必须先吃到一个 IDR 才出画面
     * （[com.nycdesk.app.media.KeyframeGate] 会把之前的 delta 全丢掉），而宿主 GOP 最长 2s。
     * 主动要一帧比等下一个 GOP 快得多。
     *
     * [reason] 不是给人看的注释，**宿主按它决定要不要退避**（`idr_gate.hpp`）：
     *   * [Msg.KEYFRAME_REASON_RECOVERY] = 本端解码器**没有参考帧**（新建/重置过）。这种
     *     情况下只有 IDR 能救，宿主不许按"上一颗 IDR 之后对端收到了几帧"退避 ——
     *     那几帧正是没有解码器时收到的（COL-264：锁屏 5 秒解锁后画面永久黑）。
     *   * [Msg.KEYFRAME_REASON_GAP] = 只丢了一帧、解码器还活着。这一条该退避：
     *     否则弱网里每丢一帧就多一颗大 IDR，链路只会更糟。
     *
     * 这条消息**不进 seq 序列**：它不是输入事件，宿主按顶层字段判别（`reason`），
     * 混进 input 的 seq 窗口只会让宿主的 stale 判定算错。
     */
    fun requestKeyframe(
        reason: String = Msg.KEYFRAME_REASON_RECOVERY,
        streamId: Int = STREAM_DESKTOP,
    ) = sendRaw(Msg.keyframeRequest(reason, streamId = streamId), label = "keyframe_request")

    /**
     * 解码闸门在等 IDR（每丢一个 delta 调一次）：第一次立刻要，之后每满一秒再要。
     *
     * 由 [com.nycdesk.app.media.VideoDecoder] 的解码线程调；限频与判断都在
     * [keyframeResync] 里，所以这里每帧被调也只是一次布尔判断。
     */
    fun onDecoderWaitingForIdr() {
        if (keyframeResync.whileWaitingForIdr(SystemClock.elapsedRealtime())) {
            // 闸门在等 IDR = 手上没有能当参考的那一帧 → Recovery（见 [requestKeyframe]）。
            sendKeyframeRequest("waiting-idr", Msg.KEYFRAME_REASON_RECOVERY, STREAM_DESKTOP)
        }
    }

    /**
     * 摄像头那一块解码器在等 IDR：与桌面同一条判据、**各自一份**限频。
     *
     * 为什么它必须自己来问：摄像头解码器是主控端新建的（打开开关、换 Surface、从控制页
     * 切到画面层都会），手上没有参考帧；而宿主那一侧只有收到这条请求才会立刻把摄像头
     * 编码器的一颗 IDR 交出去 —— 不问就只能等下一个 GOP（2 秒；现场是等不到）。
     */
    fun onCameraWaitingForIdr() {
        if (cameraKeyframeResync.whileWaitingForIdr(SystemClock.elapsedRealtime())) {
            sendKeyframeRequest("camera-waiting-idr", Msg.KEYFRAME_REASON_RECOVERY, STREAM_CAMERA)
        }
    }

    /**
     * 真的发一条 keyframe_request 并留痕（发送本身在写锁里，任意线程可调）。
     *
     * [logReason] 与 [wireReason] 分开：前者是"哪条触发路径"（现场读数要分辨），后者进协议，
     * 宿主按它决定退避。两个混成一个，日志里就再也分不出是哪条路在要 IDR 了。
     */
    private fun sendKeyframeRequest(logReason: String, wireReason: String, streamId: Int) {
        Log.i(
            TAG,
            "keyframe_request sent reason=$logReason wire=$wireReason stream=$streamId" +
                " count=${keyframeResync.requestCount + cameraKeyframeResync.requestCount}",
        )
        requestKeyframe(wireReason, streamId)
    }

    /** 关键帧被丢的次数（含未触发请求的），供诊断读数。 */
    val droppedKeyframes: Int get() = assembler.droppedKeyframeCount

    /**
     * 请求被控端锁屏（`session.lock_screen`，schema_rev 12）。
     *
     * [seq] 由界面状态机分配（不是这里自增）：ack 要按 seq 对回**哪一次点击**，
     * 而「同一时刻只允许一个在途请求」这条规则属于界面状态机，不属于传输层。
     * 成功发出去只代表消息上路了，**不代表已经锁上** —— 结果以 ack 为准。
     */
    fun requestLockScreen(seq: Long) = sendRaw(Msg.lockScreen(seq), label = "lock_screen")

    /**
     * 发一条解锁请求。口令**不进日志**：这里不打印、不抛含口令的异常。
     */
    fun requestUnlock(seq: Long, password: String) = sendRaw(Msg.unlock(seq, password), label = "unlock")

    /** 查被控端解锁服务的真状态（SCM 实查），回包是 unlock_service_state。 */
    fun requestUnlockService(seq: Long) = sendRaw(Msg.unlockServiceGet(seq), label = "unlock_service")

    /** 启停被控端的解锁服务（true = 启动）。 */
    fun setUnlockService(seq: Long, enabled: Boolean) =
        sendRaw(Msg.unlockServiceSet(seq, enabled), label = "unlock_service_set")

    /** 显示/撤掉被控端隐私遮罩（`session.privacy_screen`，schema_rev 12/38）。结果以 ack 为准。 */
    fun setPrivacyScreen(seq: Long, enabled: Boolean, blockInput: Boolean) =
        sendRaw(Msg.privacyScreen(seq, enabled, blockInput), label = "privacy_screen")

    /**
     * 发送鼠标按键 down/up，**不移动远端光标**（触摸板模式用）。
     *
     * 与 [sendButton] 的差别只在语义表达，不在 host 行为：host 的 `input_pipeline.cpp`
     * `case InputKind::MouseButton`（native/common/src/input/input_pipeline.cpp:114）只做
     * `DeliverPendingMove()` 再 `backend_.MouseButton(...)`，**从不读帧里的 x_norm/y_norm**。
     * 那个分支的注释写得很明确：「MouseButton 帧自带的 x_norm/y_norm 不参与定位」。
     *
     * 所以 [sendButton] 传进去的 point 本身也不会移动光标 —— 本方法存在的意义是把
     * 「这个坐标只是 schema 必填位的填充值、不代表意图」写成类型上无法忽视的一句话，
     * 而不是靠一次多余的绝对移动。历史上这里曾写过「host 会先定位再按键」，
     * 那是**未查证对端源码就写下的错误断言**，`DirectionHint`/`mouseButtonAtCursor`
     * 那套虚构机制就是它带出来的，已删。
     *
     * 代价是：因为本端不追踪相对位移，[cursor] 可能是旧值。它无害，前提正是 host 不看它 ——
     * 两边必须一起成立，改任一侧前先用 grep 在 input_pipeline.cpp 里确认这条注释还成立。
     */
    fun sendButtonPreservingCursor(button: String, down: Boolean) =
        send(Msg.mouseButton(++seq, cursor, button, down, displayId))

    /** 本端推算的远端光标所在位置（归一化 0..10000）；触摸板模式按键帧携带它。 */
    val cursor: NormalizedPoint get() = NormalizedPoint(cursorX, cursorY)

    /** 发送一次按键 down/up（scanCode 为 Set-1 扫描码，E0 键需带 EXTENDED 位）。 */
    fun sendKey(scanCode: Int, down: Boolean, modifiers: Int = 0) =
        send(Msg.key(++seq, scanCode, down, modifiers))

    /**
     * 发送文本（`session.text`）：用于中文等无法用扫描码表达的字符。
     *
     * @param replaceLen 从已注入文本末尾删除的 UTF-16 码元数（0=纯追加，输入法回改用）
     */
    fun sendText(text: String, replaceLen: Int = 0) =
        send(Msg.text(++textSeq, text, replaceLen))

    /**
     * 输入帧：走**可丢**的那条策略（过期即无用），任意线程可调，绝不阻塞调用线程。
     *
     * `sentValue` 记的是"入队成功"，不是"已经写到 socket 上"——它只用于界面上的
     * 「已发送」读数，而真实的写结果由写线程的失败状态反映（失败后每次入队都报错）。
     */
    /** 发一条输入帧并如实报告它有没有入队（写队列满 / 链路死 = false）。 */
    private fun sendInputMaybe(json: String): Boolean {
        val queued = enqueue(json.toByteArray(StandardCharsets.UTF_8), control = false, label = "input")
        if (queued) {
            sentValue.incrementAndGet()
        }
        return queued
    }

    private fun send(json: String) {
        // 只数真正入队的：被丢弃的输入帧如果也算"已发送"，界面那个读数会在弱网里虚高，
        // 而它正是用户判断"我的手势到底有没有出去"的唯一依据。
        if (enqueue(json.toByteArray(StandardCharsets.UTF_8), control = false, label = "input")) {
            sentValue.incrementAndGet()
        }
    }

    // ---------- SRP-6a 会话握手（可选，仅对端开启 --require-code 时使用）----------

    /**
     * 握手结果；成功前不得进入输入/视频路径（对齐 host_runner 的安全纪律）。
     *
     * 只有「通过」与「失败」两态：以前还有一态 `NotRequired`（对端先发了业务消息 =
     * 它没开 --require-code，本端放行一个未认证会话）。那一态在有配对码、无 pin 的组合下
     * 就是一条降级通道——没有 pin 时身份只剩 SRP，中间人抢先回一帧任意 JSON 就能让本端
     * 跳过认证（R-12）。要配对的宿主在握手完成前不发任何业务帧，所以只要本端手里有码，
     * 这个状态就没有任何正当来源；无码的会话根本不会走到这里（见
     * [com.nycdesk.app.net.SessionChannel] 的 runSrp）。宁可少一个状态，也不要留一条
     * 默认关着、需要时就能被打开的路。
     */
    sealed class SrpResult {
        object Ok : SrpResult()
        data class Failed(val reason: String) : SrpResult()
    }

    /**
     * 在同一条 P2P 连接上跑完整 SRP-6a 握手（hello → auth_challenge → auth_response → start）。
     * 消息是裸 JSON（无 envelope），bytes 走 base64，与 native RunClientHandshake 逐拍对齐。
     *
     * @param code 6 位配对码（与 host --require-code 一致）；@param timeoutMs 单条消息等待上限。
     * 成功后才允许发 input；任一步校验不过返回 Failed，调用方必须关链并如实报错。
     */
    fun srpHandshake(code: String, timeoutMs: Int = 10_000): SrpResult {
        // 口令必须是规范形式：宿主拿到 --require-code 后先 NormalizePairCode 再用，本端要是
        // 用原始串（大小写/连字符不同）就永远对不上，症状只有 AUTH_FAILED。与
        // native SrpClientHandshake 的构造函数同一条纪律：规范化的地方只有一处实现
        // （ConnectCode.normalize），这里再调一次是幂等的，也是最靠近报文的那一层。
        val canonical = ConnectCode.normalize(code)
        val result = srpHandshakeWith(canonical, timeoutMs)
        // 本端**一律不打**口令指纹（R-13）：6 位配对码只有 10^6 种，sha8 可离线穷举还原成
        // 码本身，而开发/CI 日志通常会被拷来拷去。App 里也没有"临时开一下"的入口
        // （不像宿主的 --log-code-digest），所以干脆不留这条路径 —— 要对照两端规范化口径，
        // 用宿主/信令那一侧的开关，本端这行只给长度与失败原因。
        logSrpCode(
            if (result is SrpResult.Failed) {
                "srp_code_failed canonical_len=${canonical.length} result=${result.reason}"
            } else {
                "srp_code canonical_len=${canonical.length}"
            },
        )
        return result
    }

    /** 配对码日志的唯一出口：生产 = Log.i；单测替换它来断言「任何路径都不打指纹」。 */
    internal fun logSrpCode(line: String) {
        srpCodeLogSink(line)
    }

    private fun srpHandshakeWith(canonical: String, timeoutMs: Int): SrpResult {
        val srp = Srp6a()
        val a = java.security.SecureRandom().let { rnd ->
            val raw = ByteArray(32)
            var value: BigInteger
            do {
                rnd.nextBytes(raw)
                value = BigInteger(1, raw)
            } while (value == BigInteger.ZERO)
            value
        }
        val aPub = srp.clientA(a)
        val nonce = ByteArray(8).also { java.security.SecureRandom().nextBytes(it) }
        val deviceId = Srp6a.DEVICE_ID

        // 拍 1：发送 HELLO（带 A + nonce）
        try {
            sendRaw(srp.encodeHello(aPub, nonce, deviceId), label = "srp:hello")
        } catch (e: Exception) {
            return SrpResult.Failed("hello 发送失败：${e.message}")
        }

        // 拍 2：读 AUTH_CHALLENGE（必须有 server_B）。
        //
        // 为什么切片轮询而不是一次 readFrameTimeout(timeoutMs)：要求配对的宿主在握手完成前
        // 不发任何业务帧，于是"一直没到"必须能按时限报出来，而不是把一次坏链路拖成 10 秒空等。
        //
        // 但"先到了别的东西"在这一拍只有一个正当解释：**对面不是那台在等配对的被控端**。
        // 当前版本的主控端/被控端在握手完成前一条业务帧都不发。以前这里判成 NotRequired 放行，
        // 于是有配对码、无 pin 的会话（身份只剩 SRP）可以被人抢先回一帧任意 JSON 降级成
        // "不需要认证"（R-12）。降级不是兼容，是把认证做成可选：这一拍只要不是 challenge
        // 就断开并报 AUTH_FAILED，理由（含标记）一路到界面。
        val framesBefore = framesReceived
        val deadline = System.currentTimeMillis() + timeoutMs
        var challengeWire: String? = null
        while (challengeWire == null) {
            val remaining = deadline - System.currentTimeMillis()
            if (remaining <= 0) break
            val wire = try {
                readFrameTimeout(minOf(250L, remaining).toInt())
            } catch (e: EOFException) {
                // 先收到业务帧、随后对端关链：同样是"该配对却没给 challenge"，
                // 不许因为对端先关了链路就把它判轻。
                if (framesReceived > framesBefore) return srpDowngradeFailure()
                return SrpResult.Failed("握手期间通道被对端关闭：${e.message}")
            }
            // 就地消费掉的推送（stats / cursor / ack）不会进 pending，`wire` 可能是它们**之后**
            // 那一帧；所以"先到的是不是 challenge"只能按帧数判，不能只看手上这条。
            if (framesReceived - framesBefore > 1) return srpDowngradeFailure()
            // null = 这一拍没读到；"" = 保活空帧。两者都不是"对端说了话"，继续等。
            if (wire.isNullOrEmpty()) {
                if (framesReceived > framesBefore) return srpDowngradeFailure()
                continue
            }
            if (isAuthChallenge(wire)) challengeWire = wire else return srpDowngradeFailure()
        }
        val challengeText = challengeWire
            ?: return SrpResult.Failed("等待 auth_challenge 超时（对端没有按配对流程回应）")
        val challenge = try {
            parseChallenge(challengeText)
        } catch (e: Exception) {
            return SrpResult.Failed("auth_challenge 解析失败：${e.message}")
        }
        if (challenge.method != Srp6a.SRP_METHOD) {
            return SrpResult.Failed("不支持的 SRP method：${challenge.method}")
        }
        if (challenge.group.isNotBlank() && challenge.group != Srp6a.SRP_GROUP) {
            return SrpResult.Failed("不支持的 SRP group：${challenge.group}")
        }

        // 拍 3：算 M1 并发送 AUTH_RESPONSE
        val salt = challenge.salt
        val premaster = try {
            srp.clientPremaster(Srp6a.SRP_USERNAME, canonical, salt, a, challenge.serverB)
        } catch (e: Exception) {
            return SrpResult.Failed("共享秘密计算失败：${e.message}")
        }
        val key = srp.sessionKey(premaster)
        val m1 = srp.proofM1(Srp6a.SRP_USERNAME, salt, aPub, challenge.serverB, key)
        val expectedM2 = srp.proofM2(aPub, m1, key)
        try {
            sendRaw(srp.encodeAuthResponse(m1, nonce, deviceId), label = "srp:auth_response")
        } catch (e: Exception) {
            return SrpResult.Failed("auth_response 发送失败：${e.message}")
        }

        // 拍 4：读 START 并验证 M2（防止假宿主只收不证）
        val replyWire = readFrameTimeout(timeoutMs)
            ?: return SrpResult.Failed("等待 start 超时")
        val root = try {
            Json.parse(replyWire) as? Map<*, *>
                ?: return SrpResult.Failed("start 不是 JSON 对象")
        } catch (e: Exception) {
            return SrpResult.Failed("start 解析失败：${e.message}")
        }
        root.str("code")?.let { code ->
            return SrpResult.Failed(
                if (code == "AUTH_FAILED") "AUTH_FAILED：配对码不匹配"
                else "$code：${root.str("message").orEmpty()}",
            )
        }
        val proofM2 = root.str("proof_m2")?.let { Base64.decode(it) }
            ?: return SrpResult.Failed("start 缺少 proof_m2")
        if (!constantTimeEquals(proofM2, expectedM2)) {
            srpAuthenticated = false
            return SrpResult.Failed("M2 校验失败：对端不是合法宿主")
        }
        srpAuthenticated = true
        // 光标通道（schema_rev 26）：`cursor_baked` 决定本端画不画本地合成光标。
        // 必须在这里读、不能在上面的通用分流里认领 —— 那会把这条 START 从 SRP 手里抢走，
        // 症状就是「start 缺少 proof_m2」（本机 HostSessionTest 11 条用例一起红过）。
        (root["cursor_baked"] as? Boolean)?.let { onSessionStart?.invoke(it) }
        return SrpResult.Ok
    }

    /**
     * 有配对码的会话在 auth_challenge 之前收到业务帧：**关链**并报 AUTH_FAILED（R-12）。
     *
     * 关链是这条判据的一半。只返回失败、把"要不要继续用这条连接"留给调用方，等于留了一条
     * "忘了关就能继续用未认证会话"的路；关掉之后写路径是终态，输入帧一律出不去
     * （[enqueueFrame] 对死链路的输入帧直接丢弃，不会悄悄写进没人收的队列）。
     */
    private fun srpDowngradeFailure(): SrpResult.Failed {
        try { close() } catch (_: Exception) { }
        return SrpResult.Failed(
            "AUTH_FAILED：对端在 auth_challenge 之前发了业务帧，本次连接未认证，已断开（$SRP_DOWNGRADE）",
        )
    }

    /**
     * 这一帧是不是 `session.auth_challenge`（id=2）。
     *
     * 判据取"有 salt 且有 server_B"：会话消息线上是裸 JSON，没有 id 字段，只能按键判
     * （与 native `protocol_dispatch.hpp` 的 Is*Json 同一套做法）。要求配对码的宿主在建链后
     * 发的第一条消息就是它，所以这里判错方向的代价是"该配对的会话被当成不需要配对"，
     * 必须判成结构而不是"看起来像"。
     */
    private fun isAuthChallenge(wire: String): Boolean {
        val root = try {
            Json.parse(wire) as? Map<*, *> ?: return false
        } catch (_: RuntimeException) {
            return false
        }
        return root["salt"] != null && root["server_B"] != null
    }

    private fun parseChallenge(wire: String): Srp6a.Challenge {
        val root = Json.parse(wire) as? Map<*, *> ?: error("challenge 不是 JSON 对象")
        val method = root.str("method") ?: error("challenge 缺 method")
        val salt = root.str("salt")?.let { Base64.decode(it) } ?: error("challenge 缺 salt")
        val serverB = root.str("server_B")?.let { BigInteger(1, Base64.decode(it)) }
            ?: error("challenge 缺 server_B")
        val group = root.str("group") ?: ""
        return Srp6a.Challenge(method, salt, serverB, group)
    }

    private fun constantTimeEquals(a: ByteArray, b: ByteArray): Boolean {
        if (a.size != b.size) return false
        var diff = 0
        for (i in a.indices) diff = diff or (a[i].toInt() xor b[i].toInt())
        return diff == 0
    }

    /**
     * 裸 JSON 帧发送（会话层不做 envelope 包装）。
     *
     * 一律走**控制帧**策略：这些消息丢了就是"用户以为做了、其实没做"，不许静默丢弃。
     * [label] 只进诊断与断言文案，让下一次能从日志看出是哪一类帧把队列顶住了。
     */
    private fun sendRaw(json: String, label: String = "control") =
        enqueue(json.toByteArray(StandardCharsets.UTF_8), control = true, label = label)

    // ---------- 媒体开关（NYCD-156：底栏的摄像头 / 声音按钮从这里发） ----------

    /**
     * `session.camera_start`（id=33，schema_rev 21）。期望值只是「期望」：实际分辨率/帧率由
     * 被控端夹到设备能力内，并在 `camera_state` 里如实回报 —— 所以这里不猜、也不回填。
     */
    override fun startCamera(): String? = trySendMedia("摄像头") { sendRaw(Msg.cameraStart(), "camera_start") }

    /** `session.camera_stop`：带的是 `camera_state` 里那台**实际在推**的设备 id。 */
    override fun stopCamera(cameraId: String): String? =
        trySendMedia("摄像头") { sendRaw(Msg.cameraStop(cameraId, "client_closed"), "camera_stop") }

    /**
     * 麦克风（`session.audio_start` / `audio_stop`，schema_rev 24，NYCD-154）。
     *
     * 空 audio_id = 系统默认设备：这是用户在拿到设备表之前最自然的请求形态，被控端会按默认
     * 设备解析并在 `audio_state` 里回报实际是哪一台。回执走 `RemoteControlInbound.AudioState`
     * → [com.nycdesk.app.session.state.MediaSwitches.onState]（界面只认回执，不认点击）。
     */
    override fun startAudio(): String? =
        trySendMedia("麦克风") { sendRaw(AudioMsg.start(), "audio_start") }

    /**
     * `session.audio_stop`：`audio_id` 必填（它就是这条消息的判别键）。
     *
     * 正常路径带的是 `audio_state` 里那台**实际在开**的设备 id；还没收到第一条 `audio_state`
     * 就点"关"时是空的，此时发 [PLACEHOLDER_AUDIO_ID]：被控端的 `AudioSession::Stop` 停的是
     * 当前在推的那一路（不信这个 id 挑设备），所以占位值不会关错设备，只是日志里难看一点。
     */
    override fun stopAudio(audioId: String): String? =
        trySendMedia("麦克风") {
            sendRaw(AudioMsg.stop(audioId.ifEmpty { PLACEHOLDER_AUDIO_ID }), "audio_stop")
        }

    /**
     * `session.host_audio`（schema_rev 29）：请求把被控端**本机扬声器**静音/取消静音。
     *
     * 与麦克风开关是两个方向：这条不改变"听不听"，只改"对面房间里听不听得见"。
     * 返回 null = 已发出；否则是给用户看的原因（与 [trySendMedia] 同一条口径）。
     */
    override fun setHostAudioMuted(muted: Boolean, seq: Long): String? =
        trySendMedia("对方外放") { sendRaw(HostAudioMsg.request(muted, seq), "host_audio") }

    /** `audio_stop` 的占位 id：只在"还没收到 audio_state 就点关"时用（见 [stopAudio]）。 */
    private val PLACEHOLDER_AUDIO_ID = "default"

    /**
     * 媒体开关的发送包装：**返回原因**而不是抛异常。
     *
     * 调用点是底栏的一枚按钮，而「还没连上」「写通道已断」在这里都是常规情况；抛出去就变成
     * 一次崩溃现场，而用户真正需要的是那句原因（它同时被塞进状态机的 hint）。
     */
    private inline fun trySendMedia(what: String, send: () -> Unit): String? = try {
        send()
        null
    } catch (e: IOException) {
        what + "开关发送失败：" + (e.message ?: e.javaClass.simpleName)
    } catch (e: RuntimeException) {
        what + "开关发送失败：" + e.javaClass.simpleName
    }

    /** 在 deadline 内读一条完整帧；复用 frameReader+pending，超时返回 null。 */
    private fun readFrameTimeout(timeoutMs: Int): String? {
        val deadline = System.currentTimeMillis() + timeoutMs
        if (!pending.isEmpty()) return pending.poll()
        val stream = input ?: throw IOException("输入通道未连接")
        val buffer = ByteArray(8_192)
        while (System.currentTimeMillis() < deadline) {
            val n = try {
                stream.read(buffer)
            } catch (_: java.net.SocketTimeoutException) {
                continue
            }
            if (n < 0) throw EOFException("握手期间通道被关闭")
            frameReader.feed(buffer.copyOfRange(0, n)).forEach { dispatchFrame(it) }
            if (!pending.isEmpty()) return pending.poll()
        }
        return null
    }

    /**
     * 读一条回环 echo；无数据（超时）返回 null，连接关闭抛 EOFException。
     * 用增量 FrameReader 兜住半包/粘包，超时不丢已攒的字节。
     */
    fun readEcho(): String? {
        if (!pending.isEmpty()) return pending.poll()
        val stream = input ?: throw IOException("输入通道未连接")
        val buffer = ByteArray(8_192)
        val n = try {
            stream.read(buffer)
        } catch (_: SocketTimeoutException) {
            return null
        }
        if (n < 0) throw EOFException("输入通道被对端关闭")
        frameReader.feed(buffer.copyOfRange(0, n)).forEach { dispatchFrame(it) }
        return pending.poll()
    }

    /** 后台回环读取线程；每收到一条 echo 回调一次，回包计数自增。 */
    fun startEchoLoop(onEcho: (String) -> Unit, onError: (Exception) -> Unit): Thread {
        val thread = Thread {
            try {
                while (!Thread.currentThread().isInterrupted) {
                    val echo = readEcho()
                    if (echo != null) {
                        echoCount++
                        onEcho(echo)
                    }
                }
            } catch (e: Exception) {
                if (!Thread.currentThread().isInterrupted) onError(e)
            }
        }
        thread.name = "nycdesk-input-echo"
        thread.isDaemon = true
        thread.start()
        return thread
    }

    /**
     * 收工：停掉三条后台线程并关闭 socket。
     *
     * 写线程的顺序是**先标记关闭并唤醒、再关 socket**：写线程可能正卡在 `out.write` 里，
     * 只有关掉 socket 才能让它立刻返回；反过来（先 join 再关）就是在这里干等一个永远
     * 不返回的 write。join 也有上限——close 可能跑在 UI 线程上，不能被一条线程拖住。
     *
     * 本仓库一个连接一个 SessionClient，从不复用，所以关闭后写路径是终态：
     * 之后再调任何 send 都会立刻 IOException，而不是悄悄写进一个没人收的队列。
     */
    override fun close() {
        // 顺序：先停心跳 → 再关 socket，避免心跳在 socket 关闭后继续写
        heartbeatStop.set(true)
        heartbeatThread?.interrupt()
        heartbeatThread = null
        feedbackStop.set(true)
        feedbackThread?.interrupt()
        feedbackThread = null
        val writer = writeLock.withLock {
            writerClosed = true
            writeQueue.clear()
            frameQueued.signalAll()
            queueSpace.signalAll()
            writerThread
        }
        try { socket?.close() } catch (_: Exception) { }
        socket = null
        writer?.interrupt()
        try {
            writer?.join(WRITE_CLOSE_JOIN_MS)
        } catch (_: InterruptedException) {
            Thread.currentThread().interrupt()
        }
        output = null
        input = null
        frameReader.reset()
        pending.clear()
        assembler.reset()
    }

    /**
     * 单测注入口：把会话挂到一条**不经过 socket** 的输出流上。
     *
     * 为什么必须有这个口子：要钉的是"写入发生在哪个线程"，而真 socket 的 OutputStream
     * 只在调用线程里执行 `write`，服务端看不到写线程——只有换成一条可记录线程的假流才
     * 测得出。`internal` 保证它不出本模块，生产路径一行都不会经过它。
     */
    internal fun attachStreamsForTest(out: OutputStream, inp: InputStream? = null) {
        output = out
        input = inp
    }

    val droppedFrames: Int get() = assembler.droppedTimeoutCount + assembler.droppedMismatchCount

    // 分类暴露：用户说"没画面"时，一眼就能分辨是丢关键帧（超时）、串帧（错片）
    // 还是流号越界（流），别再靠猜。
    val droppedTimeout: Int get() = assembler.droppedTimeoutCount
    val droppedMismatch: Int get() = assembler.droppedMismatchCount
    val droppedStream: Int get() = assembler.droppedStreamCount
    val droppedOverflow: Int get() = assembler.droppedOverflowCount

    /** 被控端当前的自适应目标（全 0 = 未启用自适应）。 */
    val adaptiveTargets: SessionTargets get() = targets

    /** 被控端上报的 QoS 计数（面板据此分开「我们没发」「编码跟不上」「链路丢了」）。 */
    val sessionQos: SessionQos get() = qos
}
