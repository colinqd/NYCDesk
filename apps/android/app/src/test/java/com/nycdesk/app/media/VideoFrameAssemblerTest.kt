package com.nycdesk.app.media

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class VideoFrameAssemblerTest {
    @Test
    fun header_littleEndianParse() {
        val p = mediaPacket(0x01020304L, 2, 5, byteArrayOf(0xAA.toByte()), timestampMs = 0x05060708L,
            streamId = 1, flags = MediaHeader.FLAG_KEYFRAME, displayId = 3)
        val h = MediaHeader.parse(p)!!
        assertEquals(2, h.version)
        assertEquals(0, h.kind)
        assertEquals(MediaHeader.FLAG_KEYFRAME, h.flags)
        assertEquals(0x01020304L, h.frameId)
        assertEquals(2, h.fragIndex)
        assertEquals(5, h.fragTotal)
        assertEquals(0x05060708L, h.timestampMs)
        assertEquals(1, h.streamId)
        assertEquals(3, h.displayId)
        assertTrue(MediaHeader.isMedia(p))
        assertFalse(MediaHeader.isMedia("{\"kind\":...}".toByteArray()))
    }

    @Test
    fun completesInOrderAndOutOfOrder() {
        val a = VideoFrameAssembler()
        val p0 = mediaPacket(1, 0, 3, byteArrayOf(1, 2), flags = MediaHeader.FLAG_KEYFRAME)
        val p1 = mediaPacket(1, 1, 3, byteArrayOf(3, 4))
        val p2 = mediaPacket(1, 2, 3, byteArrayOf(5), timestampMs = 9999L)
        assertNull(a.onPacket(p0, 0))
        assertNull(a.onPacket(p1, 0))
        val f = a.onPacket(p2, 0)!!
        assertArrayEquals(byteArrayOf(1, 2, 3, 4, 5), f.annexB)
        assertEquals(1L, f.frameId)
        assertEquals(9999L, f.timestampMs)  // 取完成那片的 header
        assertTrue(f.keyframe)               // 任一片带 keyframe 位
        assertEquals(0, a.inFlightCount)

        // 乱序：末片先到
        val b = VideoFrameAssembler()
        assertNull(b.onPacket(mediaPacket(2, 2, 3, byteArrayOf(5)), 0))
        assertNull(b.onPacket(mediaPacket(2, 0, 3, byteArrayOf(1, 2)), 0))
        val g = b.onPacket(mediaPacket(2, 1, 3, byteArrayOf(3, 4)), 0)!!
        assertArrayEquals(byteArrayOf(1, 2, 3, 4, 5), g.annexB)
    }

    @Test
    fun duplicateFragmentIsIdempotent() {
        val a = VideoFrameAssembler()
        a.onPacket(mediaPacket(3, 0, 2, byteArrayOf(1)), 0)
        a.onPacket(mediaPacket(3, 0, 2, byteArrayOf(9)), 0)  // 重复 index=0，不应再增加计数
        assertNull(a.onPacket(mediaPacket(3, 0, 2, byteArrayOf(9)), 0))
        val f = a.onPacket(mediaPacket(3, 1, 2, byteArrayOf(2)), 0)!!
        assertArrayEquals(byteArrayOf(1, 2), f.annexB)  // 保留首次到达的片
    }

    @Test
    fun fragTotalMismatchResets() {
        val a = VideoFrameAssembler()
        a.onPacket(mediaPacket(4, 0, 3, byteArrayOf(1)), 0)
        a.onPacket(mediaPacket(4, 1, 3, byteArrayOf(2)), 0)
        // 同 frame_id 突然 fragTotal=2：丢弃旧状态重建
        assertNull(a.onPacket(mediaPacket(4, 0, 2, byteArrayOf(7)), 0))
        assertEquals(1, a.droppedMismatchCount)
        val f = a.onPacket(mediaPacket(4, 1, 2, byteArrayOf(8)), 0)!!
        assertArrayEquals(byteArrayOf(7, 8), f.annexB)
    }

    @Test
    fun streamFilterAndTimeout() {
        val a = VideoFrameAssembler()
        // stream_id=2（client→host）应被丢弃
        assertNull(a.onPacket(mediaPacket(5, 0, 1, byteArrayOf(1), streamId = 2), 0))
        assertEquals(1, a.droppedStreamCount)

        // stream 0/1 正常
        assertNotNull(a.onPacket(mediaPacket(6, 0, 1, byteArrayOf(1), streamId = 1), 0))

        // 判丢的判据是**水位线**（对端完整发过更晚的帧）或绝对年龄，不是"片间静默"：
        // 静默只是本端时钟，中继+大关键帧下它每次都判错（见类注释与下面两条现场用例）。
        val b = VideoFrameAssembler()
        b.onPacket(mediaPacket(7, 0, 2, byteArrayOf(1)), 0)
        assertEquals("对端还没走过它，静默再久也不许丢", 0, b.prune(121))
        b.onPacket(mediaPacket(8, 0, 1, byteArrayOf(2)), 200)   // 更晚的帧**完整**到达
        assertEquals(1, b.prune(300))
        assertEquals(1, b.droppedTimeoutCount)
        assertEquals(0, b.inFlightCount)
    }

    @Test
    fun nonMediaRejected() {
        val a = VideoFrameAssembler()
        assertNull(a.onPacket("not a media frame".toByteArray(), 0))
        assertNull(a.onPacket(byteArrayOf(2, 0), 0)) // 太短
    }

    // —— 现场故障（2026-11-29）：4G + 反向隧道下，169 KB / 141 片的关键帧不可能在 120ms
    // 内收齐，于是**每一个关键帧**都被判超时丢掉，KeyframeGate 永远等不到关键帧，
    // 界面永久停在「等待远端 H.264 画面」。判据必须从「本帧活了多久」改成「还在不在收」。
    @Test
    fun aSlowKeyframeOfOneHundredFortyOneFragmentsStillAssembles() {
        val a = VideoFrameAssembler()
        val total = 141
        val payload = ByteArray(1200) { 7 }
        var now = 0L
        var complete: VideoFrameAssembler.CompleteFrame? = null
        for (i in 0 until total) {
            val flags = if (i == 0) MediaHeader.FLAG_KEYFRAME else 0
            complete = a.onPacket(mediaPacket(1, i, total, payload, flags = flags), now) ?: complete
            assertEquals("收到第 $i 片时不该判整帧超时", 0, a.droppedTimeoutCount)
            now += 20
        }
        assertNotNull("141 片 × 20ms 必须能拼出完整帧", complete)
        assertTrue(complete!!.keyframe)
        assertEquals(total * payload.size, complete.annexB.size)
    }

    @Test
    fun aSlowKeyframeArrivingOutOfOrderStillAssembles() {
        val a = VideoFrameAssembler()
        val total = 141
        val payload = ByteArray(64) { 3 }
        var now = 0L
        var complete: VideoFrameAssembler.CompleteFrame? = null
        for (i in (0 until total).reversed()) {
            val flags = if (i == 0) MediaHeader.FLAG_KEYFRAME else 0
            complete = a.onPacket(mediaPacket(2, i, total, payload, flags = flags), now) ?: complete
            now += 20
        }
        assertNotNull(complete)
        // 拼接必须按 frag_index 原始顺序，不是到达顺序。
        assertEquals(payload[0], complete!!.annexB[0])
    }

    @Test
    fun aFrameThatTricklesForeverIsCappedByAbsoluteAge() {
        // 对端一直以「刚好不超时」的节奏挤牙膏：绝对上限必须兜住，否则一帧能挂一整场会话。
        val a = VideoFrameAssembler(maxFrameAgeMs = 500)
        var now = 0L
        var dropped = 0
        for (i in 0 until 40) {
            a.onPacket(mediaPacket(4, i % 8, 8, byteArrayOf(9)), now)
            now += 100
            dropped = a.droppedTimeoutCount
            if (dropped > 0) break
        }
        assertEquals("超过 maxFrameAge 必须丢", 1, dropped)
    }

    @Test
    fun overflowDropsTheOldestFrameAndCountsIt() {
        // 4 个并发帧 × 169KB 之上还有余量；上限只兜意外，不参与正常路径。
        val a = VideoFrameAssembler(maxInFlightFrames = 2)
        a.onPacket(mediaPacket(10, 0, 4, byteArrayOf(1)), 0)
        a.onPacket(mediaPacket(11, 0, 4, byteArrayOf(2)), 1)
        a.onPacket(mediaPacket(12, 0, 4, byteArrayOf(3)), 2)
        assertEquals(2, a.inFlightCount)
        assertEquals(1, a.droppedOverflowCount)
        // 最旧的（frame 10）被丢，新的两帧还在。
        a.onPacket(mediaPacket(11, 1, 4, byteArrayOf(4)), 3)
        a.onPacket(mediaPacket(12, 1, 4, byteArrayOf(5)), 4)
        assertEquals(1, a.droppedOverflowCount)
    }
    // —— 现场第三次（2026-12-05 16:15，第二次连接 + 中继 + 6.3 Mbps）：`收帧 10 · drop 超时=55`
    // 而宿主侧 `video_tx frames=116 keyframes=22`、`unfulfilled=0` —— 帧真的发出来了，
    // 是**收端把关键帧判死**。同一时刻面板上的 `6000.0 fps` 是这一拍的痕迹：读线程卡了一下
    // （6 帧在同一毫秒里被处理完），卡完那一片正是关键帧缺的那一片，却先被 prune 判了超时。
    @Test
    fun aReadThreadStallBetweenFragmentsDoesNotKillTheKeyframe() {
        val a = VideoFrameAssembler()
        val total = 109                      // 130 759 B / 1200 B（kMaxFragmentPayload）
        val payload = ByteArray(1200) { 5 }
        var now = 0L
        var complete: VideoFrameAssembler.CompleteFrame? = null
        var firstAtMs = -1L
        for (i in 0 until total) {
            val flags = if (i == 0) MediaHeader.FLAG_KEYFRAME else 0
            val got = a.onPacket(mediaPacket(1, i, total, payload, flags = flags), now)
            if (got != null && firstAtMs < 0) {
                complete = got
                firstAtMs = now
            }
            // 第 40 片之后读线程卡了 320ms（现场那段 `6000.0 fps`），片间隔因此 > 120ms 静默阈值。
            now += if (i == 40) 320 else 2
        }
        assertEquals("片间抖动不许把关键帧判成超时", 0, a.droppedTimeoutCount)
        assertNotNull("关键帧必须能拼出来（否则解码器永远等不到 IDR）", complete)
        assertTrue(complete!!.keyframe)
        assertEquals(total * payload.size, complete.annexB.size)
    }

    /**
     * 任务书要求的三种输入一起上：**二次连接 + 大关键帧 + 断网抖动**，首帧必须 1 秒内出。
     *
     * "二次连接"在这里是**新的组帧器**（新会话从零开始）；"断网抖动"是两段 300ms 的空洞；
     * "大关键帧"是 130 KB / 109 片。判据不是"没报错"，而是**拿到 keyframe 完整帧的时刻**。
     */
    @Test
    fun firstKeyframeArrivesWithinOneSecondOnSecondConnectionWithJitter() {
        val a = VideoFrameAssembler()          // 第二段会话：干净的组帧器
        val total = 109
        var now = 0L
        var firstKeyframeAtMs = -1L
        // 两段 300ms 的空洞（> 120ms 静默阈值），其余按 2ms 一片。
        val holes = setOf(20, 70)
        for (i in 0 until total) {
            val flags = if (i == 0) MediaHeader.FLAG_KEYFRAME else 0
            val got = a.onPacket(mediaPacket(900, i, total, ByteArray(1200) { 1 }, flags = flags), now)
            if (got != null && got.keyframe && firstKeyframeAtMs < 0) firstKeyframeAtMs = now
            now += if (i in holes) 300 else 2
        }
        assertNotNull("二次连接的第一颗 IDR 必须在 1 秒内收齐", firstKeyframeAtMs.takeIf { it >= 0 })
        assertTrue(
            "首帧用时 ${firstKeyframeAtMs}ms 超过 1 秒预算",
            firstKeyframeAtMs in 0L..1000L,
        )
        assertEquals(0, a.droppedTimeoutCount)
    }

    /**
     * 但「还在收」不等于「永不超时」：**对端已经走过这一帧**（更晚的 frame_id 的分片到了）
     * 才是"这一帧缺的片永远不会再来"的唯一证据 —— 有序链路上，更晚的片都到了，前面的就不会再缺。
     *
     * 宿主半帧发送失败（`video_send_failures`）是线上唯一能造出这种形态的路径；这时必须丢掉、
     * 计一次、并且（关键帧时）触发重新请求 IDR，否则解码器会一直等一个不存在的片。
     */
    @Test
    fun aFrameIsDroppedOnceThePeerMovedPastIt() {
        val a = VideoFrameAssembler()
        val droppedKeyframes = java.util.concurrent.atomic.AtomicInteger()
        a.onKeyframeDropped = { droppedKeyframes.incrementAndGet() }
        a.onPacket(mediaPacket(3, 0, 5, byteArrayOf(1), flags = MediaHeader.FLAG_KEYFRAME), 0)
        a.onPacket(mediaPacket(3, 1, 5, byteArrayOf(2), flags = MediaHeader.FLAG_KEYFRAME), 30)
        assertEquals("对端还没走过它，不许丢", 0, a.droppedTimeoutCount)
        // 对端开始发下一帧（说明 frame 3 剩下的片不会再来）
        val next = a.onPacket(mediaPacket(4, 0, 1, byteArrayOf(3), flags = MediaHeader.FLAG_KEYFRAME), 200)
        assertNotNull("新帧照常组装", next)
        // 水位线在上一条完成后就已经越过 frame 3；下一次 prune（下一片的入口）才清账。
        assertEquals(1, a.prune(400))
        assertEquals(1, a.droppedTimeoutCount)
        assertEquals(1, a.droppedKeyframeCount)
        assertEquals("关键帧被丢必须通知上层重新要 IDR", 1, droppedKeyframes.get())
    }

    /** 帧数上限依旧兜住内存：一帧无限挤牙膏到达绝对上限时必须丢（与"对端走过"无关）。 */
    @Test
    fun aFrameThatNeverFinishesIsCappedByAbsoluteAgeEvenWithoutNewerFrames() {
        val a = VideoFrameAssembler(maxFrameAgeMs = 300)
        a.onPacket(mediaPacket(7, 0, 9, byteArrayOf(1)), 0)
        a.onPacket(mediaPacket(7, 1, 9, byteArrayOf(2)), 100)
        assertEquals(0, a.droppedTimeoutCount)
        a.onPacket(mediaPacket(7, 2, 9, byteArrayOf(3)), 320)   // 超过绝对寿命
        assertEquals(1, a.droppedTimeoutCount)
    }


    // ---- 两路各自一份状态（2026-12-05 第三次现场「每 8 秒丢一颗关键帧」）----
    //
    // 桌面上线 stream_id=0、摄像头 stream_id=1，两路各有自己的 frame_id 递增序列。改前按
    // frame_id 单键存在飞帧、水位线全局一个，于是摄像头那一路的帧一完成就把桌面还在拼的关键帧
    // 判成"被越过"—— 下面是那件事的反面：两路交错时谁都不许判死谁。

    @Test
    fun `摄像头那一路的帧完成不许把桌面那颗关键帧判死`() {
        val a = VideoFrameAssembler()
        var dropped = 0
        a.onKeyframeDropped = { dropped++ }
        // 桌面关键帧 frame_id=100，只到了首片。
        assertNull(a.onPacket(mediaPacket(100, 0, 2, byteArrayOf(1), flags = MediaHeader.FLAG_KEYFRAME), 0))
        // 摄像头一路更高序号的帧接连完成（两个编码器，序号没有可比性）。
        assertNotNull(a.onPacket(mediaPacket(500, 0, 1, byteArrayOf(9), streamId = 1), 10))
        assertNotNull(a.onPacket(mediaPacket(501, 0, 1, byteArrayOf(9), streamId = 1), 20))
        assertEquals(0, a.droppedKeyframeCount)
        assertEquals(0, dropped)
        // 桌面那颗关键帧的尾片终于到了：它必须还能成帧。
        val frame = a.onPacket(mediaPacket(100, 1, 2, byteArrayOf(2)), 30)
        assertNotNull("桌面关键帧被另一路的水位线判死了", frame)
        assertTrue(frame!!.keyframe)
        assertEquals(0, frame.streamId)
    }

    @Test
    fun `两路的同号帧不许互相拼接`() {
        val a = VideoFrameAssembler()
        // 同一时刻两路都在 frame_id=7，但分片数不同（不同的编码器、不同的帧大小）。
        assertNull(a.onPacket(mediaPacket(7, 0, 2, byteArrayOf(0xA0.toByte())), 0))
        assertNull(a.onPacket(mediaPacket(7, 0, 3, byteArrayOf(0xB0.toByte()), streamId = 1), 1))
        assertEquals(0, a.droppedMismatchCount)
        assertNull(a.onPacket(mediaPacket(7, 1, 3, byteArrayOf(0xB1.toByte()), streamId = 1), 2))
        val camera = a.onPacket(mediaPacket(7, 2, 3, byteArrayOf(0xB2.toByte()), streamId = 1), 3)
        assertNotNull("摄像头那一路的同号帧被桌面那一路的片数判成错片", camera)
        assertArrayEquals(byteArrayOf(0xB0.toByte(), 0xB1.toByte(), 0xB2.toByte()), camera!!.annexB)
        assertEquals(1, camera.streamId)
        val desktop = a.onPacket(mediaPacket(7, 1, 2, byteArrayOf(0xA1.toByte())), 4)
        assertNotNull(desktop)
        assertArrayEquals(byteArrayOf(0xA0.toByte(), 0xA1.toByte()), desktop!!.annexB)
        assertEquals(0, desktop.streamId)
        assertEquals(0, a.droppedMismatchCount)
    }

    @Test
    fun `对端换了编码器序号从头重来之后这一路还活得下去`() {
        val a = VideoFrameAssembler()
        // 旧编码器：已经完整收到过 600。
        assertNotNull(a.onPacket(mediaPacket(600, 0, 1, byteArrayOf(1)), 0))
        assertEquals(0, a.streamRelaunchCount)
        // 重建之后新编码器从 0 开始：不重置水位线的话，这一路之后每一帧都会被判成"被越过"。
        assertNull(a.onPacket(mediaPacket(0, 0, 2, byteArrayOf(2)), 10))
        val first = a.onPacket(mediaPacket(0, 1, 2, byteArrayOf(3)), 11)
        assertNotNull("重建后的第一帧被判成被越过", first)
        assertNotNull(a.onPacket(mediaPacket(1, 0, 1, byteArrayOf(4)), 12))
        assertEquals(0, a.droppedTimeoutCount)
        assertEquals(1, a.streamRelaunchCount)
    }

    @Test
    fun `被判越过的关键帧要报出是被谁越过、缺了哪几片`() {
        val a = VideoFrameAssembler()
        val seen = mutableListOf<VideoFrameAssembler.Superseded>()
        a.onKeyframeDropped = { seen.add(it) }
        // 关键帧 frame_id=10 共 5 片，只到了前 3 片（尾巴被吃了）。
        repeat(3) { assertNull(a.onPacket(mediaPacket(10, it, 5, byteArrayOf(1), flags = MediaHeader.FLAG_KEYFRAME), 0)) }
        // 同一路后一帧完整到了：水位线越过 10。
        assertNotNull(a.onPacket(mediaPacket(11, 0, 1, byteArrayOf(2)), 100))
        // 下一条包触发 prune。
        a.onPacket(mediaPacket(12, 0, 2, byteArrayOf(3)), 120)
        assertEquals(1, seen.size)
        val info = seen.single()
        assertEquals(0, info.streamId)
        assertEquals(10L, info.frameId)
        assertEquals(11L, info.byFrameId)
        assertEquals(5, info.fragTotal)
        assertEquals(2, info.missing)
        assertEquals(3, info.missingFrom)
        assertTrue("缺的是末尾连续两片，应当认成截断", info.tailLoss)
        assertEquals(120L, info.ageMs)
    }

    @Test
    fun `中间有洞不算截断`() {
        val a = VideoFrameAssembler()
        val seen = mutableListOf<VideoFrameAssembler.Superseded>()
        a.onKeyframeDropped = { seen.add(it) }
        // 第 2 片缺、第 4 片到了：末尾是齐的，洞在中间。
        listOf(0, 1, 3, 4).forEach {
            assertNull(a.onPacket(mediaPacket(20, it, 5, byteArrayOf(1), flags = MediaHeader.FLAG_KEYFRAME), 0))
        }
        assertNotNull(a.onPacket(mediaPacket(21, 0, 1, byteArrayOf(2)), 10))
        a.onPacket(mediaPacket(22, 0, 2, byteArrayOf(3)), 20)
        val info = seen.single()
        assertEquals(1, info.missing)
        assertEquals(2, info.missingFrom)
        assertFalse("缺口在中间，不是尾巴", info.tailLoss)
    }

}
