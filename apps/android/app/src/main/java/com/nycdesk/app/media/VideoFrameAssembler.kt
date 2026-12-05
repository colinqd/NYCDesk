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
 *   - **判丢只看两条可观测的事实**：①对端已经**完整**发过一个更晚的 `frame_id`
 *     （`highestCompletedFrameId`）—— 有序链路上，更晚的帧都齐了，说明这一帧缺的片
 *     永远不会再来；②超过 [maxFrameAgeMs] 绝对年龄。
 *     不再用「片间静默 > 120ms」：那是**本端**时钟的猜测。2026-12-05 第二次现场
 *     （中继 RTT 869 ms、6 Mbps、IDR 40–131 KB）里，一个 131 KB 的关键帧本身就要 175 ms
 *     传完，片间隙跨过 120 ms 是**正常**的，于是**每一个 IDR 都被判死**
 *     （`drops_keyframe=183`、`收帧 61` 全是小 P 帧、首帧 83 秒未出现），而每次判死
 *     又触发一次 `keyframe_request`、宿主再发一颗同样大的 IDR —— 自激励闭环。
 *     静默判据的每一次误判都不只是丢一帧，而是丢掉了唯一能恢复画面的那颗 IDR。
 *   - timestamp_ms / display_id 取**完成那一片**的 header（对齐 native 回填，video_wire.cpp:111-112）。
 *
 * 非线程安全：由单条读取线程串行调用（SessionClient 的读循环）。
 */
class VideoFrameAssembler(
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

    /**
     * 已经**完整收到过**的最大 frame_id：这是"对端走过某一帧"的唯一事实（见 [prune]）。
     *
     * 为什么是"完整收到"而不是"收到过某一片"：半个帧的形态在线上只由宿主半帧发送失败
     * 产生（`video_send_failures`）；而顺序链路上只要有一片更晚帧的数据到了，前面那一帧
     * 缺的片就一定已经全部交付过。用"完整到达"当水位线，语义最窄、最不容易误伤。
     */
    private var highestCompletedFrameId = Long.MIN_VALUE

    /**
     * 判丢的帧数（面板上仍显示为 `drop 超时=`：字段名沿用历史，判据已经不是"超时"而是
     * "对端走过 / 活过头"两个事实，见 [prune]）。名字没改是为了不打断现场读数的 grep。
     */
    val droppedTimeoutCount: Int get() = droppedTimeouts
    val droppedMismatchCount: Int get() = droppedMismatch
    val droppedStreamCount: Int get() = droppedStream

    /** 超出在飞预算被丢的最旧帧数（兜意外，不参与正常路径）。 */
    val droppedOverflowCount: Int get() = droppedOverflow

    /** 被判丢（水位线越过或活过头）的帧里有多少是**关键帧**——这几个才触发 keyframe_request。 */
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
        if (header.frameId > highestCompletedFrameId) highestCompletedFrameId = header.frameId
        return CompleteFrame(
            frameId = header.frameId,
            timestampMs = header.timestampMs,
            displayId = header.displayId,
            keyframe = slot.keyframe,
            annexB = joined,
        )
    }

    /**
     * 清理**对端已经走过**或**活过头**的帧；返回被丢弃的 frame_id 数量。
     *
     * 两条判据（都见类注释）：水位线越过这一帧，或超过绝对年龄。
     * 没有"片间静默"这一条 —— 理由写进类注释了：静默是**本端**的时钟，中继+大关键帧下
     * 它每一次都判错，而它判掉的是唯一能恢复画面的那颗 IDR。
     */
    fun prune(nowMs: Long): Int {
        var count = 0
        val it = inFlight.entries.iterator()
        while (it.hasNext()) {
            val entry = it.next()
            val slot = entry.value
            val ageMs = nowMs - slot.createdAtMs
            val superseded = entry.key < highestCompletedFrameId
            if (superseded || ageMs > maxFrameAgeMs) {
                it.remove()
                droppedTimeouts++
                count++
                if (slot.keyframe) {
                    // 所有分片都带 Keyframe 标志（video_wire.cpp 逐片写 flags），
                    // 所以只要收到过任意一片就知道这帧是不是关键帧。这里的回调是
                    // "对端确实走过了一颗没拼出来的关键帧"的证据，上层据此（限频后退避地）
                    // 重新要一颗 —— 与"静默超时"不同，这个信号不会在慢链路上误报。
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
        // 水位线也是**这条链路**的事实：换会话/重建通道后，上一场的 frame_id 不能拿来判这一场。
        highestCompletedFrameId = Long.MIN_VALUE
    }

    val inFlightCount: Int get() = inFlight.size
}
