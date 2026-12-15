package com.nycdesk.app.media

import com.nycdesk.app.protocol.ParameterSetCache

/**
 * 能接收一条完整帧的东西。真机上是 [VideoDecoder]（MediaCodec），单测里是假解码器。
 *
 * 为什么要有这个接口：整帧「喂给谁」是纯逻辑，而 MediaCodec 只能在设备上验。
 * 把收帧口收窄成一个方法，JVM 单测就能拿假解码器跑通「换 Surface → 新解码器 → 首帧」
 * 整条路，而不是只测拼接与限频这些小零件（零件全绿、合起来黑屏，这个仓库出过多次）。
 */
interface FrameSink {
    fun submit(frame: VideoFrameAssembler.CompleteFrame)
}

/**
 * 一条**画面接收路径**：Surface → 解码器 → 帧 → 首帧。
 *
 * 为什么把这条接线从 Activity 里搬出来：COL-264（锁屏解锁后黑屏，必须重连才有画面）
 * 的三条现场证据都落在这一小段逻辑上 —— 新解码器何时建、建完谁去要 IDR、
 * 首帧等多久、参数集从哪来。它以前散在 [MainActivity] 的 `launchDecoder` 与
 * `watchFirstFrame` 两处，没有任何 JVM 用例能驱动「换 Surface」这条路，
 * 于是这条路上每一次修复都只能靠真机碰（2026-12-05 起同一个症状出现三次）。
 *
 * **新解码器自己负责把画面顶起来**，这是本类的中心判据，也是 COL-264 的修法：
 *   * 参数集（CSD）由本端缓存跨解码器保留，建解码器时交给它 —— 不指望对端重发 CSD；
 *   * 建好就立刻要一颗 IDR（不等丢帧、不等超时）；
 *   * 首帧等待是**每块解码器**一条，等到就撤、等不到就按 [FirstFrameWatchdog] 重问。
 *
 * 其余两条判据：同一块 surface 再来一次不重建；surface 销毁只拆绑在它身上的那一个
 * （换 surface 时 created 可能先于 destroyed 投递）。
 *
 * 纯逻辑、不碰 android.*，时钟由调用方传入（见 [poll]），所以整条路可以按毫秒驱动。
 */
class VideoReceivePath<D : FrameSink>(
    /**
     * 造一个接到 [surface] 上的解码器。
     *
     * [sets] 是本端手里最新的 SPS/PPS（没有则为 null），由本类在 configure 前交出去。
     * **为什么必须由这一层交**：新建的解码器不能指望对端在下一颗 IDR 里重发 CSD ——
     * 被控端的 MF 编码器只有在拿得到 `MF_MT_MPEG_SEQUENCE_HEADER` 缓存时才给 IDR 补前置
     * （`native/win_media/encoder_mf.cpp:787-794`），拿不到时那颗 IDR 就是裸的，而
     * `MediaCodec` 没见过 SPS/PPS 就永远不 emit `INFO_OUTPUT_FORMAT_CHANGED` ——
     * 用户看到的就是黑屏 + 日志里 `size=unreported`（COL-264 现场）。
     */
    private val open: (surface: Any, sets: ParameterSetCache.Sets?) -> D,
    private val close: (D) -> Unit,
    /**
     * 要一颗 IDR。[logReason] 只说明「哪条路在要」；限频由会话层按 reason 决定
     * （新解码器走 [KeyframeResync] 的退避，首帧兜底走 [FirstFrameWatchdog] 自己的节拍）。
     */
    private val requestIdr: (logReason: String) -> Unit,
    private val watchdog: FirstFrameWatchdog = FirstFrameWatchdog(),
    private val parameterSets: ParameterSetCache = ParameterSetCache(),
) {
    private val slot = DecoderSlot(close)

    /** 当前这块解码器还没出过画面（= 它的首帧等待还开着）。 */
    private var awaiting = false

    /** 当前这块解码器是不是带着参数集建起来的。 */
    private var decoderHasCsd = false

    private var rebinds = 0

    /** 当前解码器吃了几帧。收帧在读线程、读数在 UI 线程，所以按 volatile 走。 */
    @Volatile
    private var fedToCurrent = 0

    /** 当前解码器（没有则 null）。 */
    fun decoder(): D? = slot.current()

    /** 本轮等待的起点（毫秒）；没在等时为 [FirstFrameWatchdog.NO_TIME]。 */
    fun waitingSinceMs(): Long = watchdog.waitingSinceMs

    /** 现场读数：换过几次解码器、当前解码器吃了几帧、参数集在不在手上。 */
    fun stats(): Stats = Stats(
        rebinds = rebinds,
        fed = fedToCurrent,
        decoderHasCsd = decoderHasCsd,
        hasParameterSets = parameterSets.hasParameterSets,
    )

    /**
     * 某块 surface 可用了（`surfaceCreated` 与「进画面时现成的那一块」都走这里）。
     *
     * 新建解码器时**它自己**把参数集与 IDR 都安排好：这是 COL-264 修法的落点。
     * 不许再出现「等用户重连」或者「等宿主下一个 GOP」这种依赖。
     *
     * @return 是否**新建**了解码器（false = 复用原来那个）。
     */
    fun onSurfaceReady(surface: Any, nowMs: Long): Boolean {
        val sets = parameterSets.snapshot()
        if (!slot.acquire(surface) { open(surface, sets) }) return false
        rebinds++
        fedToCurrent = 0
        decoderHasCsd = sets != null
        awaiting = true
        watchdog.onDecoderStarted(nowMs)
        // 从零起解的解码器要一颗带参考帧的 IDR：立刻要，别等首帧超时那一拍。
        requestIdr(REASON_DECODER_STARTED)
        return true
    }

    fun onSurfaceGone(surface: Any) {
        slot.releaseIf(surface)
        if (slot.current() == null) awaiting = false
    }

    fun onFrame(frame: VideoFrameAssembler.CompleteFrame) {
        // 参数集只出现在关键帧里；缓存**跨解码器**保留，所以换 Surface 之后新解码器拿得到。
        if (frame.keyframe) parameterSets.observeAnnexB(frame.annexB)
        val sink = slot.current() ?: return
        fedToCurrent++
        sink.submit(frame)
    }

    fun onFirstFrame() {
        awaiting = false
        watchdog.onFirstFrame()
    }

    /**
     * 每秒一拍：**这块解码器**还在等首帧就按 [FirstFrameWatchdog] 的节拍重问一颗 IDR。
     *
     * 判据必须是「当前这块解码器等到了没有」，不是「这场会话上过屏没有」—— 后者在锁屏解锁
     * 之后永远为 true，兜底就再也不会跑到（COL-264 现场：`first_frame=none` 打完一次之后
     * 再没有第二次请求，用户只能重连）。
     *
     * @return 这一拍是否真的发了请求（Activity 用同一个返回值决定打不打 `first_frame=none`）。
     */
    fun poll(nowMs: Long): Boolean {
        if (!awaiting || !watchdog.isArmed) return false
        if (!watchdog.poll(nowMs)) return false
        requestIdr(REASON_FIRST_FRAME_TIMEOUT)
        return true
    }

    /** 断开连接 / Activity 销毁：无条件拆掉解码器，并让下一场会话重新从零等首帧。 */
    fun release() {
        slot.release()
        // 参数集跟着会话走：换成另一台被控端（或它换了分辨率）之后，上一场那套 SPS 与新码流
        // 对不上，拿它 configure 会按错的尺寸解 —— 比「没有参数集」更糟。新会话从自己的
        // 第一颗 IDR 重新学。
        parameterSets.reset()
        awaiting = false
        decoderHasCsd = false
        fedToCurrent = 0
    }

    data class Stats(
        val rebinds: Int,
        val fed: Int,
        /** 当前解码器建起来时有没有参数集（false = 它在等对端发 CSD，先天不足）。 */
        val decoderHasCsd: Boolean,
        /** 本端手里有没有参数集（= 下一个新解码器能不能自己起来）。 */
        val hasParameterSets: Boolean,
    )

    companion object {
        /** 新解码器刚刚建起来：手里没有任何参考帧。 */
        const val REASON_DECODER_STARTED = "decoder-started"

        /** 首帧兜底到点（见 [FirstFrameWatchdog]）。 */
        const val REASON_FIRST_FRAME_TIMEOUT = "first-frame-timeout"
    }
}
