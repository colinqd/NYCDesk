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
 *   - 120ms 未完成丢弃（native frame_assembler.hpp:30）。
 *   - timestamp_ms / display_id 取**完成那一片**的 header（对齐 native 回填，video_wire.cpp:111-112）。
 *
 * 非线程安全：由单条读取线程串行调用（SessionClient 的读循环）。
 */
class VideoFrameAssembler(
    private val timeoutMs: Long = 120L,
    private val acceptedStreams: Set<Int> = setOf(0, 1),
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
    )

    private val inFlight = HashMap<Long, InFlight>()
    private var droppedTimeouts = 0
    private var droppedMismatch = 0
    private var droppedStream = 0

    val droppedTimeoutCount: Int get() = droppedTimeouts
    val droppedMismatchCount: Int get() = droppedMismatch
    val droppedStreamCount: Int get() = droppedStream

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
            )
            inFlight[header.frameId] = slot
        }

        if (header.flags and MediaHeader.FLAG_KEYFRAME != 0) slot.keyframe = true
        if (slot.fragments[header.fragIndex] == null) {
            slot.fragments[header.fragIndex] = payload
            slot.received++
        }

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

    /** 清理超时未完成的帧；返回被丢弃的 frame_id 数量。 */
    fun prune(nowMs: Long): Int {
        var count = 0
        val it = inFlight.values.iterator()
        while (it.hasNext()) {
            val slot = it.next()
            if (nowMs - slot.createdAtMs > timeoutMs) {
                it.remove()
                droppedTimeouts++
                count++
            }
        }
        return count
    }

    fun reset() {
        inFlight.clear()
    }

    val inFlightCount: Int get() = inFlight.size
}
