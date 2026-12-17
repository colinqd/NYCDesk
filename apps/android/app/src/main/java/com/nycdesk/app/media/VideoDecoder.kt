package com.nycdesk.app.media

import com.nycdesk.app.protocol.ParameterSetCache

import android.media.MediaCodec
import android.util.Log
import android.media.MediaFormat
import android.view.Surface
import java.util.concurrent.LinkedBlockingQueue

/**
 * H.264 解码上屏（Android 侧，纯 MediaCodec，无 JNI/native 库）。
 *
 * 口径见 reports/evidence/g4a/research/media-decision.md §4/§6：
 *   - video/avc，整帧 Annex-B（SPS/PPS 带内）直接 queueInputBuffer；
 *   - PTS = timestamp_ms * 1000（us，对齐 client_runner.cpp:342）；
 *   - configure 直接输出到 Surface（最省路径，不回拷 YUV）；
 *   - 解码在独立后台单线程，不阻塞 UI。
 *
 * 首帧真正 releaseOutputBuffer(idx, true) 后回调 [onFirstFrame]——UI 据此撤掉 PARTIAL 文案；
 * 在此之前 PARTIAL 保持，不伪造成功。任何 MediaCodec 异常经 [onError] 上报。
 *
 * 真实画面尺寸只从 [MediaCodec.INFO_OUTPUT_FORMAT_CHANGED] 拿（经 [onVideoSizeChanged] 上报）：
 * configure 时填的宽高只是给解码器分配缓冲的提示，AVC 的实际尺寸写在码流 SPS 里，
 * 由解码器自己决定。拿 configure 的值当尺寸源，画面会被按一个猜的比例摆放。
 */
class VideoDecoder(
    private val surface: Surface,
    private val onFirstFrame: () -> Unit,
    private val onError: (String) -> Unit,
    private val onVideoSizeChanged: (VideoSize) -> Unit = {},
    /**
     * 闸门在等 IDR 时回调（每丢一个 delta 调一次）。
     *
     * 为什么要回调：等下一个 GOP（3s）的代价是画面白卡三秒，而协议里有
     * `session.keyframe_request` —— 主动要一个 IDR 通常几百毫秒就有。
     * 限频不在这一层（这里每帧都可能被调），由 [com.nycdesk.app.media.KeyframeResync] 决定发不发。
     */
    private val onWaitingForIdr: () -> Unit = {},
    /**
     * 每一帧**上屏之前**的一跳（解码线程）。
     *
     * 存在的唯一理由：`viewport_ack` 描述的是「下一帧覆盖桌面的哪一块」，它与那一帧是两条
     * 消息、到达时刻不同。几何必须在那一帧真的上屏的同一刻落地 —— 先落地就是「旧帧按新矩形
     * 摆一帧」，后落地就是「新帧按旧矩形摆一帧」，两种都是用户眼里的跳一下。
     * 调用方在这里同步等主线程落地（上限几十毫秒，一次手势 0~2 次）。
     */
    private val onBeforePresent: () -> Unit = {},
    /**
     * 一帧**已经上屏**时的 pts（解码器报告的值，微秒）。
     *
     * 光标通道用它做时间对齐（docs/session-channels.md §3.5）：只有当正在显示的那一帧的
     * pts >= cursor.pts_us 时才把指针画上去。取 `onBeforePresent` 的时机不行 —— 那一跳在
     * releaseOutputBuffer **之前**，此刻屏幕上的还是上一帧。
     */
    private val onPresented: (Long) -> Unit = {},
    /**
     * configure 时给的**提示**尺寸（不是真实尺寸）。
     *
     * 为什么必须能改：部分解码器（模拟机的 C2 软解就是）在第一次
     * INFO_OUTPUT_FORMAT_CHANGED 里报的是 configure 的提示值，而不是码流 SPS 里的真实值。
     * 桌面那一路提示 1920x1080 无所谓（它本来就接近），但摄像头的 640x480 流被报成
     * 1920x1080 时，小窗会按 16:9 摆一块 4:3 的内容 —— 脸被拉宽。
     */
    private val hintWidth: Int = CONFIG_HINT_WIDTH,
    private val hintHeight: Int = CONFIG_HINT_HEIGHT,
) : AutoCloseable, FrameSink {

    /**
     * configure 时交给解码器的参数集本体（裸 NAL，`csd-0`/`csd-1`）；见 [withParameterSets]。
     *
     * 存在成可变字段而不是构造参数：本类的构造参数已经有 9 个，再加两个会让
     * `LongParameterList` 破门禁，而那条规则的门槛是这个仓库刻意收着的
     * （`apps/android/detekt.yml` 写明不许往 baseline 加新条目）。这两个值只在
     * [start] 之前落定一次，之后不变。
     */
    private var csdSps: ByteArray? = null
    private var csdPps: ByteArray? = null

    /**
     * 把参数集交给这块解码器 —— **必须在 [start] 之前调用**（configure 在解码线程里做，
     * 调晚了这一帧就已经按「没有 CSD」配置过了）。
     *
     * 为什么必须能传：这块解码器可能是**会话中途**换 Surface 之后新建的（锁屏解锁、转屏），
     * 本端手里没有参考帧，而对端不保证在下一颗 IDR 里重发 SPS/PPS ——
     * 被控端的 MF 编码器只有在拿得到 `MF_MT_MPEG_SEQUENCE_HEADER` 缓存时才补前置
     * （`native/win_media/encoder_mf.cpp:787-794`）。参数集由本端缓存直接喂进来，
     * 新解码器就与「对端会不会重发 CSD」无关了（COL-264）。
     */
    fun withParameterSets(sets: ParameterSetCache.Sets?): VideoDecoder {
        csdSps = sets?.sps
        csdPps = sets?.pps
        return this
    }
    private val queue = LinkedBlockingQueue<VideoFrameAssembler.CompleteFrame>()
    private var codec: MediaCodec? = null
    private var firstFrameDone = false
    private val bufferInfo = MediaCodec.BufferInfo()

    /** 最近一次上报的可见尺寸；只在变化时回调，避免每帧刷 UI。 */
    private var reportedSize: VideoSize? = null

    @Volatile
    private var running = false
    private var queuedInputs = 0
    private var renderedTotal = 0

    /** 「进队列 → 上屏」的客户端一段延迟（NYCD-263：用户说有点卡，先量再改）。 */
    private val latency = LatencyMeter()

    /** 此刻还排在解码线程前面的帧数（界面的 1 Hz 读数用；判据见 reports/NYCD-263.md）。 */
    val queuedFrames: Int get() = queue.size

    /** `p50=..ms p95=..ms n=..`；样本不足时 null（不编数）。 */
    val latencySummary: String? get() = latency.summary()

    /**
     * 读数里用来区分哪一路（桌面 / 摄像头）：两条流各有自己的解码器与延迟。
     *
     * 不放进构造参数：构造器已经在 detekt 基线里登记了「参数过多」（基线只许删不许加），
     * 而名字只在构造后立即定一次，用链式名字更合适。
     */
    var diagLabel: String = "video"
    private var thread: Thread? = null

    fun start() {
        if (running) return
        running = true
        thread = Thread({ decodeLoop() }, "nycdesk-video-decode").apply {
            isDaemon = true
            start()
        }
    }

    /** 提交一帧完整 Annex-B（由读取线程调用，非阻塞入队）。 */
    override fun submit(frame: VideoFrameAssembler.CompleteFrame) {
        if (running) {
            latency.onSubmitted(android.os.SystemClock.elapsedRealtime())
            queue.offer(frame)
        }
    }

    private fun decodeLoop() {
        try {
            val c = MediaCodec.createDecoderByType("video/avc")
            val format = MediaFormat.createVideoFormat(
                MediaFormat.MIMETYPE_VIDEO_AVC, hintWidth, hintHeight
            )
            // csd-0/csd-1 是解码器初始化的唯一硬前提（AVC 的真实尺寸也写在 SPS 里）。
            // 有缓存就交出去；没有就照旧靠码流带内（对端每颗 IDR 都带的话也没问题）。
            csdSps?.let { format.setByteBuffer("csd-0", java.nio.ByteBuffer.wrap(it)) }
            csdPps?.let { format.setByteBuffer("csd-1", java.nio.ByteBuffer.wrap(it)) }
            c.configure(format, surface, null, 0)
            c.start()
            codec = c

            Log.i(
                TAG,
                "codec started (surface=$surface csd=${if (csdSps != null && csdPps != null) 1 else 0})",
            )
            // 新解码器只能从 IDR 起解（没有参考帧，delta 帧解出来是空的）。surface 重建之后
            // 队列里排着的下一帧大概率是 delta，见 KeyframeGate 的说明。
            val keyframeGate = KeyframeGate()
            while (running || !queue.isEmpty()) {
                val frame = queue.poll(200, java.util.concurrent.TimeUnit.MILLISECONDS) ?: continue
                if (!keyframeGate.allows(frame.keyframe)) {
                    // 丢 delta 等 IDR：顺手向对端要一个，别让用户干等下一个 GOP。
                    onWaitingForIdr()
                    latency.onDiscarded()
                    continue
                }
                if (queuedInputs == 0 && keyframeGate.dropped() > 0) {
                    // 对齐那一刻留一行：事后能分辨「重建后等了多久才有画面」和「重建根本没成功」。
                    Log.i(TAG, "codec aligned on keyframe: dropped=${keyframeGate.dropped()}" +
                        " frameId=${frame.frameId}")
                }

                // 提交输入：整帧 Annex-B；PTS 用 timestamp_ms*1000（us）
                var idx = c.dequeueInputBuffer(INPUT_TIMEOUT_US)
                while (idx < 0 && running) {
                    idx = c.dequeueInputBuffer(INPUT_TIMEOUT_US)
                }
                if (idx < 0) {
                    latency.onDiscarded()
                    continue
                }
                val buf = c.getInputBuffer(idx)
                if (buf == null) {
                    latency.onDiscarded()
                    continue
                }
                buf.clear()
                if (frame.annexB.size > buf.capacity()) {
                    // 整帧超过输入 buffer：丢弃并计数（MediaCodec 默认 buffer 通常足够一帧）
                    latency.onDiscarded()
                    continue
                }
                buf.put(frame.annexB)
                c.queueInputBuffer(idx, 0, frame.annexB.size, frame.timestampMs * 1000L, 0)
                if (queuedInputs == 0) {
                    // 只打第一条：新解码器要能出画面，必须收到一个带 SPS/PPS 的 IDR，
                    // 而「收到输入」与「出了输出」是两件事 —— 卡在哪一跳要能从日志分开。
                    Log.i(TAG, "first input queued: bytes=${frame.annexB.size} keyframe=${frame.keyframe}" +
                        " frameId=${frame.frameId}")
                }
                queuedInputs++

                // 驱动输出：把解码帧渲染到 Surface
                drainOutput(c)
            }
        } catch (e: Throwable) {
            Log.w(TAG, "decode loop failed: ${e.message ?: e.javaClass.simpleName}")
            if (running) onError("解码器异常：${e.message ?: e.javaClass.simpleName}")
        } finally {
            releaseCodec()
        }
    }

    /** 输出循环：处理 INFO_OUTPUT_FORMAT_CHANGED / 正常帧 / 错误码。 */
    private fun drainOutput(c: MediaCodec) {
        var guard = 0
        var timeoutUs = OUTPUT_TIMEOUT_US
        while (guard++ < MAX_DRAIN) {
            val outIndex = c.dequeueOutputBuffer(bufferInfo, timeoutUs)
            // 只有第一轮等输出，之后立刻返回，避免一帧驱动把解码线程卡住。
            timeoutUs = 0L
            when {
                outIndex >= 0 -> {
                    // 先落地与这一帧配对的几何，再上屏（见 onBeforePresent 的说明）。
                    onBeforePresent()
                    c.releaseOutputBuffer(outIndex, true) // true = 渲染到 Surface
                    latency.onRendered(android.os.SystemClock.elapsedRealtime())
                    // 光标对齐（§3.5）：这一帧的时间戳就是"屏上现在是哪一帧"的唯一事实。
                    onPresented(bufferInfo.presentationTimeUs)
                    if (!firstFrameDone) {
                        firstFrameDone = true
                        Log.i(TAG, "first output rendered (flags=${bufferInfo.flags})")
                        onFirstFrame()
                    }
                    renderedTotal++
                    // 每 60 帧一行：把「帧在到」与「帧在上屏」分成两个数。2026-12-09 的现场
                    // 是装配计数一路涨、小窗一动不动，而这两件事在老日志里长得一模一样 ——
                    // 这一行就是用来分开它们的（那一轮的真凶是宿主漏发关键帧位，不是解码器）。
                    if (renderedTotal % 60 == 1) {
                        Log.i(
                            TAG,
                            "render diag rendered=" + renderedTotal + " queued=" + queue.size +
                                " inputs=" + queuedInputs +
                                " " + diagLabel + "_latency " + (latency.summary() ?: "n/a"),
                        )
                    }
                    if (bufferInfo.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM != 0) return
                }
                // Surface 模式不用重新 configure，但**真实尺寸只在这里拿得到**。
                outIndex == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED -> reportOutputFormat(c)
                outIndex == MediaCodec.INFO_TRY_AGAIN_LATER -> return
                else -> {
                    onError("解码输出错误码：$outIndex")
                    return
                }
            }
        }
    }

    /**
     * 从输出格式里解出可见尺寸并上报。
     *
     * 优先用 crop rect：解码器的输出 buffer 常按宏块对齐（1080 → 1088），
     * 直接取 format 宽高会让 letterbox 比例和点击落点都稳定偏一点。
     */
    private fun reportOutputFormat(c: MediaCodec) {
        val format = c.outputFormat
        val size = VideoSizeResolver.resolve(
            formatWidth = intOrZero(format, MediaFormat.KEY_WIDTH),
            formatHeight = intOrZero(format, MediaFormat.KEY_HEIGHT),
            crop = cropOf(format),
        ) ?: return
        if (size == reportedSize) return
        reportedSize = size
        onVideoSizeChanged(size)
    }

    private fun intOrZero(format: MediaFormat, key: String): Int =
        if (format.containsKey(key)) format.getInteger(key) else 0

    /** crop rect 四个键必须齐全；缺一个就当解码器没报 crop。 */
    private fun cropOf(format: MediaFormat): CropRect? {
        val keys = listOf(KEY_CROP_LEFT, KEY_CROP_TOP, KEY_CROP_RIGHT, KEY_CROP_BOTTOM)
        if (!keys.all { format.containsKey(it) }) return null
        return CropRect(
            left = format.getInteger(KEY_CROP_LEFT),
            top = format.getInteger(KEY_CROP_TOP),
            right = format.getInteger(KEY_CROP_RIGHT),
            bottom = format.getInteger(KEY_CROP_BOTTOM),
        )
    }

    private fun releaseCodec() {
        try {
            codec?.stop()
            codec?.release()
        } catch (_: Exception) { }
        codec = null
    }

    override fun close() {
        running = false
        queue.clear()
        latency.reset()
        thread?.interrupt()
        try { thread?.join(500) } catch (_: InterruptedException) { }
        releaseCodec()
    }

    companion object {
        private const val TAG = "NycdeskVideo"

        private const val INPUT_TIMEOUT_US = 100_000L    // 100ms
        private const val OUTPUT_TIMEOUT_US = 100_000L
        private const val MAX_DRAIN = 64

        /** configure 的宽高只是缓冲分配的提示，不是尺寸事实源（真实尺寸见 reportOutputFormat）。 */
        private const val CONFIG_HINT_WIDTH = 1920
        private const val CONFIG_HINT_HEIGHT = 1080

        // MediaFormat.KEY_CROP_* 是 API 28 才有的常量；minSdk 24，这里写字面量，
        // 免得在低版本设备上引用到一个不存在于运行期类里的字段。
        private const val KEY_CROP_LEFT = "crop-left"
        private const val KEY_CROP_TOP = "crop-top"
        private const val KEY_CROP_RIGHT = "crop-right"
        private const val KEY_CROP_BOTTOM = "crop-bottom"
    }
}
