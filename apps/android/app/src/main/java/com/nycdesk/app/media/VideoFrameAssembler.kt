package com.nycdesk.app.media

/**
 * 视频帧重组器（纯 Kotlin，可 JVM 单测）。口径对齐 native frame_assembler.cpp:85-175。
 *
 * 核心纪律：
 *   - 成帧条件 = 同一 frame_id 收齐 frag_total 个不同 frag_index（**不看 EndOfFrame**，
 *     因为乱序时末片可能先到；native 接收端完全不读 EndOfFrame，见 frame_assembler.cpp:145-151）。
 *   - frag_index 归位后按序拼接；重复分片幂等（native :133-139）。
 *   - frag_total 突变 → 丢弃旧状态并重建（native TotalMismatch :125-130）。
 *   - 只消费 stream_id ∈ {0,1}（host→client，peer_session.cpp:300-303）。
 *   - **超时按「还在不在收」判，不按「本帧活了多久」判**：同一帧两片之间静默超过
 *     [timeoutMs] 才算超时，另有一条 [maxFrameAgeMs] 绝对上限兜住挤牙膏的对端。
 *     native `frame_assembler.hpp:30` 的 120ms 是**局域网**口径（同机/千兆），
 *     手机上这条链路是 4G + 反向隧道：一个 169 KB / 141 片的关键帧要 0.5~1.5 s，
 *     按「活了多久」判会把**每一个关键帧**都丢掉（2026-11-29 现场：界面永久
 *     「等待远端 H.264 画面」）。改判据而不是放大常数，是因为「活了多久」是对链路
 *     带宽的猜测，猜错就丢画面；「还在收」是观测事实。
 *   - timestamp_ms / display_id 取**完成那一片**的 header（对齐 native 回填，video_wire.cpp:111-112）。
 *
 * 非线程安全：由单条读取线程串行调用（SessionClient 的读循环）。
 */
class VideoFrameAssembler(
    /** 同一帧两片之间允许的最大静默；超过即认为这条链路把剩下的片丢了。 */
    private val timeoutMs: Long = 120L,
    private val acceptedStreams: Set<Int> = setOf(0, 1),
    /** 一帧从首片算起的绝对上限：兜住「刚好不超时地挤牙膏」的对端。 */
    private val maxFrameAgeMs: Long = 5_000L,
    private val maxInFlightFrames: Int = 4,
    private val maxInFlightBytes: Int = 8 * 1024 * 1024,
) {
    /** 拼好的完整帧：Annex-B H.264 字节流（SPS/PPS 带内），可直接喂 MediaCodec。 */
    data class CompleteFrame(
        val frameId: Long,
        val timestampMs: Long,
        val displayId: Int,
        val keyframe: Boolean,
        val annexB: ByteArray,
    )

    private data class InFlight(
        var fragTotal: Int,
        val fragments: Array<ByteArray?>,
        var received: Int,
        var keyframe: Boolean,
        val createdAtMs: Long,
        var lastProgressMs: Long,
        var bytes: Int,
    )

    private val inFlight = HashMap<Long, InFlight>()

    /**
     * 关键帧被判超时丢弃时的回调（由 [net.SessionClient] 接成 keyframe_request）。
     *
     * 为什么要这个钩子：丢了关键帧之后 App 只能干等下一个 GOP（被控端 3s），
     * 那 3 秒就是用户看到的「画面卡住」。主动要一个 IDR 比等快得多，
     * 而「要不要限频、什么时候发」不属于组帧器，所以这里只报事实。
     */
    var onKeyframeDropped: (() -> Unit)? = null

    private var droppedTimeouts = 0
    private var droppedKeyframes = 0
    private var droppedMismatch = 0
    private var droppedStream = 0
    private var droppedOverflow = 0

    val droppedTimeoutCount: Int get() = droppedTimeouts
    val droppedMismatchCount: Int get() = droppedMismatch
    val droppedStreamCount: Int get() = droppedStream

    /** 超出在飞预算被丢的最旧帧数（兜意外，不参与正常路径）。 */
    val droppedOverflowCount: Int get() = droppedOverflow

    /** 超时被丢的帧里有多少是**关键帧**——这几个才会触发 keyframe_request。 */
    val droppedKeyframeCount: Int get() = droppedKeyframes

    /**
     * 喂一条媒体帧（含 20B 头），收齐则返回 [CompleteFrame]，否则 null。
     * @param frame 外层 framing 解出的完整载荷（首字节 0x02 + 20B 头 + 分片载荷）。
     * @param nowMs 单调时钟毫秒，用于超时判定。
     */
    fun onPacket(frame: ByteArray, nowMs: Long): CompleteFrame? {
        val header = MediaHeader.parse(frame) ?: return null
        if (header.streamId !in acceptedStreams) {
            droppedStream++
            return null
        }
        if (header.fragTotal <= 0 || header.fragIndex < 0 || header.fragIndex >= header.fragTotal) {
            return null
        }
        // 先清理超时帧（含当前 frame 之前积攒的旧帧）
        prune(nowMs)

        val payload = frame.copyOfRange(MediaHeader.SIZE, frame.size)
        var slot = inFlight[header.frameId]
        if (slot != null && slot.fragTotal != header.fragTotal) {
            // frag_total 突变：丢弃旧状态重建（TotalMismatch）
            droppedMismatch++
            inFlight.remove(header.frameId)
            slot = null
        }
        if (slot == null) {
            slot = InFlight(
                fragTotal = header.fragTotal,
                fragments = arrayOfNulls(header.fragTotal),
                received = 0,
                keyframe = false,
                createdAtMs = nowMs,
                lastProgressMs = nowMs,
                bytes = 0,
            )
            inFlight[header.frameId] = slot
        }

        if (header.flags and MediaHeader.FLAG_KEYFRAME != 0) slot.keyframe = true
        if (slot.fragments[header.fragIndex] == null) {
            slot.fragments[header.fragIndex] = payload
            slot.received++
            slot.bytes += payload.size
        }
        slot.lastProgressMs = nowMs
        enforceBudget()

        // 成帧唯一条件：收齐 frag_total（不读 EndOfFrame）
        if (slot.received != slot.fragTotal) return null

        val joined = ByteArray(slot.fragments.sumOf { it?.size ?: 0 })
        var offset = 0
        for (frag in slot.fragments) {
            if (frag == null) return null // 理论不可达（received==fragTotal）
            System.arraycopy(frag, 0, joined, offset, frag.size)
            offset += frag.size
        }
        inFlight.remove(header.frameId)
        return CompleteFrame(
            frameId = header.frameId,
            timestampMs = header.timestampMs,
            displayId = header.displayId,
            keyframe = slot.keyframe,
            annexB = joined,
        )
    }

    /**
     * 清理超时未完成的帧；返回被丢弃的 frame_id 数量。
     *
     * 两条判据都必须成立才丢：**静默**超过 [timeoutMs]，或**总寿命**超过 [maxFrameAgeMs]。
     * 只看 `createdAtMs` 会把慢链路上的大关键帧全部判死（见类注释）。
     */
    fun prune(nowMs: Long): Int {
        var count = 0
        val it = inFlight.values.iterator()
        while (it.hasNext()) {
            val slot = it.next()
            val idleMs = nowMs - slot.lastProgressMs
            val ageMs = nowMs - slot.createdAtMs
            if (idleMs > timeoutMs || ageMs > maxFrameAgeMs) {
                it.remove()
                droppedTimeouts++
                count++
                if (slot.keyframe) {
                    // 所有分片都带 Keyframe 标志（video_wire.cpp 逐片写 flags），
                    // 所以只要收到过任意一片就知道这帧是不是关键帧。
                    droppedKeyframes++
                    onKeyframeDropped?.invoke()
                }
            }
        }
        return count
    }

    /**
     * 在飞预算：帧数 + 字节数双上限，超了就丢**最旧**的那帧并计数。
     *
     * 为什么需要：一帧 169 KB × 若干并发帧就能吃掉几 MB；「还在收」的判据放宽之后，
     * 一个只会挤牙膏的对端理论上能把内存吃到 OOM。丢最旧而不是拒绝新的，是因为新帧
     * 才是当前画面——留着旧帧只会让用户看到更老的画面。
     */
    private fun enforceBudget() {
        while (inFlight.size > maxInFlightFrames || totalInFlightBytes() > maxInFlightBytes) {
            var oldest: Long? = null
            var oldestCreated = Long.MAX_VALUE
            for ((id, slot) in inFlight) {
                if (slot.createdAtMs < oldestCreated) {
                    oldestCreated = slot.createdAtMs
                    oldest = id
                }
            }
            if (oldest == null) return
            inFlight.remove(oldest)
            droppedOverflow++
        }
    }

    private fun totalInFlightBytes(): Int = inFlight.values.sumOf { it.bytes }

    fun reset() {
        inFlight.clear()
    }

    val inFlightCount: Int get() = inFlight.size
}
