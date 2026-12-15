package com.nycdesk.app.media

import com.nycdesk.app.protocol.AnnexB
import com.nycdesk.app.protocol.ParameterSetCache

/**
 * 「会话中途换 Surface」的夹具：假宿主 + 假 Surface + 假解码器（见 VideoReceivePathTest）。
 *
 * 为什么要做到这一层：COL-264 的现场（锁屏解锁后黑屏、`size=unreported`）发生在
 * **换 Surface → 新解码器 → 宿主继续发 P 帧/IDR** 这条路上，而这套仓库里没有任何 JVM
 * 用例能驱动这条路 —— 零件（拼接、闸门、限频）各有用例，合起来那条路只能靠真机碰。
 *
 * 三方各自只做现场里真实存在的那一点点：
 *   * **假宿主**：会话开工发一颗带 SPS/PPS 的 IDR（现场假设①：参数集只在会话开始时发过），
 *     之后静止桌面上只有 P 帧；收到 `keyframe_request` 才强制一颗 IDR。这颗 IDR **默认不带**
 *     参数集 —— 对应 `native/win_media/encoder_mf.cpp:787-794`：只有当输出类型的
 *     `MF_MT_MPEG_SEQUENCE_HEADER` 非空时才补前置，拿不到缓存序列头时宿主补不出来。
 *   * **假 Surface**：两个不同的对象身份（`DecoderSlot` 按身份比较，与真机一致）。
 *   * **假解码器**：模型照 MediaCodec 的两条硬事实 —— 没见过 SPS/PPS 就**永远不会**
 *     emit `INFO_OUTPUT_FORMAT_CHANGED`（现场读数 `size=unreported`），不是 IDR 就不出画面。
 *
 * 时序一律取**最有利**的一侧：请求在同一个 tick 内就被兑现，每 tick 也有帧在到。
 * 这样用例红了只可能是逻辑问题，不可能是"时间没给够"。
 */
internal class RebindLab {

    /** 锁屏前后的两块 Surface。 */
    val surfaceA = Any()
    val surfaceB = Any()

    var nowMs = 0L
        private set

    /** 发出的 IDR 请求（含 reason，用来分辨是哪条触发路径）。 */
    val idrRequests = mutableListOf<String>()

    val decoders = mutableListOf<FakeDecoder>()

    private var frameId = 0L

    /** 宿主这一次「强制 IDR」的响应是否带参数集；现场假设①下为 false。 */
    var forcedIdrCarriesParams = false

    /** 设为 false 模拟「这一次请求没兑现」（IDR 在链路上丢了 / 宿主压掉了）。 */
    var hostHonoursRequests = true

    lateinit var path: VideoReceivePath<FakeDecoder>
        private set

    init {
        path = VideoReceivePath(
            open = { _, sets -> FakeDecoder(sets) { path.onFirstFrame() }.also { decoders += it } },
            close = { decoder -> decoder.closed = true },
            requestIdr = { reason -> askIdr(reason) },
        )
    }

    val decoder: FakeDecoder? get() = path.decoder()

    private fun askIdr(reason: String) {
        idrRequests.add(reason)
        // 现场是几十毫秒后到；这里同 tick 兑现，见类注释。
        if (hostHonoursRequests) deliverIdr(withParams = forcedIdrCarriesParams)
    }

    /** 会话开工：Surface 可用 + 宿主那一颗带参数集的 IDR（本次会话唯一一次 CSD）。 */
    fun startSession() {
        path.onSurfaceReady(surfaceA, nowMs)
        deliverIdr(withParams = true)
    }

    /** 锁屏：系统销毁 Surface（解码器随之拆掉，后面的帧直接丢）。 */
    fun lock() {
        path.onSurfaceGone(surfaceA)
    }

    /** 解锁：系统给一块新的 Surface。 */
    fun unlock() {
        path.onSurfaceReady(surfaceB, nowMs)
    }

    /** 静止桌面上的一帧：不是关键帧。 */
    fun hostPFrame() {
        deliver(VideoFrameAssembler.CompleteFrame(
            frameId = ++frameId,
            timestampMs = nowMs,
            displayId = 0,
            keyframe = false,
            annexB = annexB(testSlice),
        ))
    }

    /** 宿主强制的一颗 IDR；[withParams] 决定它带不带 SPS/PPS。 */
    fun deliverIdr(withParams: Boolean) {
        deliver(VideoFrameAssembler.CompleteFrame(
            frameId = ++frameId,
            timestampMs = nowMs,
            displayId = 0,
            keyframe = true,
            annexB = if (withParams) annexB(testSps, testPps, testIdr) else annexB(testIdr),
        ))
    }

    private fun deliver(frame: VideoFrameAssembler.CompleteFrame) {
        path.onFrame(frame)
    }

    /**
     * 走一秒：先推进时钟再喂一拍兜底，并让宿主在这期间照常发一帧 P。
     *
     * @return 这一拍是否发了 IDR 请求
     */
    fun tick(): Boolean {
        nowMs += 1_000L
        hostPFrame()
        return path.poll(nowMs)
    }

    /** 3 秒窗口（issue 的验收口径：解锁后 3 秒内 `first_frame=ok`）。 */
    fun firstFrameWithin(seconds: Int): Boolean {
        repeat(seconds) { tick() }
        return decoder?.rendered == true
    }
}

/**
 * 假解码器：MediaCodec 的两条硬事实 —— 有没有拿到 SPS/PPS、这一帧是不是 IDR。
 *
 * 交付验收的事实只有一条：**`rendered`**。真机上它就是
 * `INFO_OUTPUT_FORMAT_CHANGED` + `releaseOutputBuffer(idx, true)`，也就是
 * `first_frame=ok`；`rejected` 数的是「喂进来了但解不了」的帧（真机上表现为
 * `size=unreported` 一直不变）。
 */
internal class FakeDecoder(
    /** configure 时拿到的参数集（= MediaCodec 的 csd-0/csd-1）；null = 没有。 */
    private val csd: ParameterSetCache.Sets?,
    private val onRendered: (FakeDecoder) -> Unit,
) : FrameSink {

    /** 参数集在不在手上：configure 给的那一份，或者码流里带内重发过的那一份。 */
    private var hasParameterSets = csd != null

    var rendered = false
        private set
    var rejected = 0
        private set
    var accepted = 0
        private set
    var closed = false

    override fun submit(frame: VideoFrameAssembler.CompleteFrame) {
        val scan = AnnexB.scan(frame.annexB)
        // 带内重发的参数集也认 —— MediaCodec 在码流里看到新的 SPS/PPS 会自己重新初始化。
        if (scan.sps && scan.pps) hasParameterSets = true
        if (!rendered) {
            // 没有参数集就没有输出格式，也就没有第一帧：MediaCodec 不会替我们猜 SPS。
            if (!scan.idr || !hasParameterSets) {
                rejected++
                return
            }
            rendered = true
            accepted++
            onRendered(this)
            return
        }
        accepted++
    }
}
