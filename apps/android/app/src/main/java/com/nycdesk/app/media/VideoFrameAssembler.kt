package com.nycdesk.app.media

/**
 * 视频帧重组器（纯 Kotlin，可 JVM 单测）。口径对齐 native frame_assembler.cpp:85-175。
 *
 * 核心纪律：
 *   - 成帧条件 = 同一 frame_id 收齐 frag_total 个不同 frag_index（**不看 EndOfFrame**，
 *     因为乱序时末片可能先到；native 接收端完全不读 EndOfFrame，见 frame_assembler.cpp:145-151）。
 *   - frag_index 归位后按序拼接；重复分片幂等（native :133-139）。
 *   - frag_total 突变 → 丢弃旧状态并重建（native TotalMismatch :125-130）。
 *   - 只消费 stream_id ∈ {0,1}（host→client，peer_session.cpp:300-303），但**每一路各自一份
 *     状态**（见下方「两路」一段）。
 *   - **判丢只看两条可观测的事实**：①同一路里对端已经**完整**发过一个更晚的 `frame_id`
 *     （该路的水位线）—— 有序链路上，更晚的帧都齐了，说明这一帧缺的片永远不会再来；
 *     ②超过 [maxFrameAgeMs] 绝对年龄。
 *     不再用「片间静默 > 120ms」：那是**本端**时钟的猜测。2026-12-05 第二次现场
 *     （中继 RTT 869 ms、6 Mbps、IDR 40–131 KB）里，一个 131 KB 的关键帧本身就要 175 ms
 *     传完，片间隙跨过 120 ms 是**正常**的，于是**每一个 IDR 都被判死**
 *     （`drops_keyframe=183`、收帧 61 全是小 P 帧、首帧 83 秒未出现），而每次判死
 *     又触发一次 `keyframe_request`、宿主再发一颗同样大的 IDR —— 自激励闭环。
 *     静默判据的每一次误判都不只是丢一帧，而是丢掉了唯一能恢复画面的那颗 IDR。
 *   - timestamp_ms / display_id 取**完成那一片**的 header（对齐 native 回填，video_wire.cpp:111-112）。
 *
 * 两路（2026-12-05 第三次现场「稳态每 8 秒丢一颗关键帧」）：
 *
 * 桌面上线走 `stream_id=0`、摄像头走 `stream_id=1`，两路**各有自己的 frame_id 递增序列**
 * （两个编码器）。改前按 `frame_id` 单键存在飞帧、水位线也是全局一个，于是摄像头那一路的帧
 * 一完成，就把桌面那颗还在拼的关键帧判成「被越过」→ 丢 → 要 IDR → 那颗 IDR 又被下一颗摄像头
 * 帧「越过」。这与 native 的口径正好相反：native 每路一份 `StreamState`，头注释写着
 * 「摄像头流的一次超时不该被当成桌面丢帧」「两路交错时那份『最近』会属于另一路」。
 * 现在键是 `(stream_id, frame_id)`，水位线也是每路一份 —— 判据的坐标系必须与它描述的事实同源。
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
        val streamId: Int = 0,
    )

    /**
     * 一颗关键帧被判死时的**取证**（由 [onKeyframeDropped] 交给上层，只报事实）。
     *
     * 为什么要把这些数带出去：现场只能看到「`keyframe_request reason=dropped` 每 8 秒一次」，
     * 而"为什么丢"有三种完全不同的成因 —— 对端换了编码器（frame_id 从 0 重来）、
     * 某一颗大帧的**尾部**被链路吃掉（缺的是末尾连续几片）、或者中间零星丢片。
     * 三种成因的处置不同，所以日志里必须同时有**这一帧**、**被谁越过**、**缺了哪几片**。
     */
    data class Superseded(
        val streamId: Int,
        val frameId: Long,
        /** 同一路里已经完整收到的更大 frame_id（越过者）。 */
        val byFrameId: Long,
        val fragTotal: Int,
        val missing: Int,
        /** 缺的第一片的下标（-1 = 没有缺片）。 */
        val missingFrom: Int,
        /**
         * 缺的是不是**末尾连续一段**：`true` = 像被截断（对端/中继把尾巴吃了），
         * `false` = 中间有洞（真正的丢片或两路交错）。
         */
        val tailLoss: Boolean,
        val ageMs: Long,
        val inFlightFrames: Int,
    )

    private data class FrameKey(val streamId: Int, val frameId: Long)

    private data class InFlight(
        var fragTotal: Int,
        val fragments: Array<ByteArray?>,
        var received: Int,
        var keyframe: Boolean,
        val createdAtMs: Long,
        var bytes: Int,
    )

    private val inFlight = HashMap<FrameKey, InFlight>()

    /**
     * 关键帧被判死时的回调（由 [net.SessionClient] 接成 keyframe_request）。
     *
     * 为什么要这个钩子：丢了关键帧之后 App 只能干等下一个 GOP（被控端 3s），
     * 那 3 秒就是用户看到的「画面卡住」。主动要一个 IDR 比等快得多，
     * 而「要不要限频、什么时候发」不属于组帧器，所以这里只报事实。
     */
    var onKeyframeDropped: ((Superseded) -> Unit)? = null

    private var droppedTimeouts = 0
    private var droppedKeyframes = 0
    private var droppedMismatch = 0
    private var droppedStream = 0
    private var droppedOverflow = 0
    private var relaunchedStreams = 0

    /**
     * **每一路**已经完整收到过的最大 frame_id：这是"对端在这一路上走过某一帧"的唯一事实（见 [prune]）。
     *
     * 为什么必须按路分开：两路是两个编码器、两条独立的 frame_id 序列，拿一路的水位线去判另一路，
     * 判掉的永远是「另一路正在拼的那一颗关键帧」（现场每 8 秒一次）。
     */
    private val highestCompletedByStream = HashMap<Int, Long>()

    /**
     * frame_id 回退多少才认定「对端换了编码器、序号从头开始」。
     *
     * 判据是**离得够远**：一条有序流上，同一路里新出现的帧不可能倒着走几十帧；
     * 而编码器重建（视口变化/故障重建）之后序号从 0 重来，与旧水位线差的就是整场会话的帧数。
     * 取 30 帧（30fps 下 1 秒）：比任何正常迟到都远，又比一次重建的近。
     */
    private val restartGap = 30L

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

    /** 检测到「对端换了编码器、frame_id 从头重来」的次数（每路一次计一次）。 */
    val streamRelaunchCount: Int get() = relaunchedStreams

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

        val key = FrameKey(header.streamId, header.frameId)
        val payload = frame.copyOfRange(MediaHeader.SIZE, frame.size)
        var slot = inFlight[key]
        if (slot == null) {
            relaunchIfCounterRestarted(header.streamId, header.frameId)
            slot = InFlight(
                fragTotal = header.fragTotal,
                fragments = arrayOfNulls(header.fragTotal),
                received = 0,
                keyframe = false,
                createdAtMs = nowMs,
                bytes = 0,
            )
            inFlight[key] = slot
        } else if (slot.fragTotal != header.fragTotal) {
            // frag_total 突变：丢弃旧状态重建（TotalMismatch）
            droppedMismatch++
            inFlight.remove(key)
            slot = InFlight(
                fragTotal = header.fragTotal,
                fragments = arrayOfNulls(header.fragTotal),
                received = 0,
                keyframe = false,
                createdAtMs = nowMs,
                bytes = 0,
            )
            inFlight[key] = slot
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
        inFlight.remove(key)
        val watermark = highestCompletedByStream[header.streamId]
        if (watermark == null || header.frameId > watermark) {
            highestCompletedByStream[header.streamId] = header.frameId
        }
        return CompleteFrame(
            frameId = header.frameId,
            timestampMs = header.timestampMs,
            displayId = header.displayId,
            keyframe = slot.keyframe,
            annexB = joined,
            streamId = header.streamId,
        )
    }

    /**
     * 这一路的水位线比新来的首片还高出 [restartGap] 帧：认定对端换了编码器，序号从头开始。
     *
     * 为什么必须处理：编码器重建之后 frame_id 回到 0，旧水位线还在几百帧上，于是**这一路
     * 之后所有的帧**都会被判成"被越过"—— 画面永久停住，而且计数与"链路丢帧"长得一模一样。
     * 反过来（不重置）会更糟：reset 之后没有任何一条判据能再成立。
     */
    private fun relaunchIfCounterRestarted(streamId: Int, frameId: Long) {
        val watermark = highestCompletedByStream[streamId] ?: return
        if (watermark - frameId < restartGap) return
        // 这一路手上还有没拼完的帧时不重置：那是"旧帧还在到"，不是新的一场序号。
        if (inFlight.keys.any { it.streamId == streamId }) return
        highestCompletedByStream.remove(streamId)
        relaunchedStreams++
    }

    /**
     * 清理**同一路里对端已经走过**或**活过头**的帧；返回被丢弃的帧_id 数量。
     *
     * 两条判据（都见类注释）：该路水位线越过这一帧，或超过绝对年龄。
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
            val watermark = highestCompletedByStream[entry.key.streamId]
            val superseded = watermark != null && entry.key.frameId < watermark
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
                    onKeyframeDropped?.invoke(
                        describeSuperseded(
                            entry.key, slot, watermark ?: entry.key.frameId, ageMs,
                        ),
                    )
                }
            }
        }
        return count
    }

    /** 把「哪一帧、被谁越过、缺哪几片」拼成一条可观测的事实（见 [Superseded]）。 */
    private fun describeSuperseded(
        key: FrameKey,
        slot: InFlight,
        byFrameId: Long,
        ageMs: Long,
    ): Superseded {
        var missing = 0
        var firstMissing = -1
        var lastReceived = -1
        for (index in 0 until slot.fragTotal) {
            if (slot.fragments[index] == null) {
                missing++
                if (firstMissing < 0) firstMissing = index
            } else {
                lastReceived = index
            }
        }
        // 末尾连续缺失 = 像是被截断（对端半帧发出/中继把尾巴吃了）；否则是中间有洞。
        val tailLoss = missing > 0 && lastReceived < firstMissing
        return Superseded(
            streamId = key.streamId,
            frameId = key.frameId,
            byFrameId = byFrameId,
            fragTotal = slot.fragTotal,
            missing = missing,
            missingFrom = firstMissing,
            tailLoss = tailLoss,
            ageMs = ageMs,
            inFlightFrames = inFlight.size,
        )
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
            var oldest: FrameKey? = null
            var oldestCreated = Long.MAX_VALUE
            for ((key, slot) in inFlight) {
                if (slot.createdAtMs < oldestCreated) {
                    oldestCreated = slot.createdAtMs
                    oldest = key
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
        highestCompletedByStream.clear()
    }

    val inFlightCount: Int get() = inFlight.size

    /** 某一路的在飞帧数（两路交错时诊断用）。 */
    fun inFlightCount(streamId: Int): Int = inFlight.keys.count { it.streamId == streamId }
}
