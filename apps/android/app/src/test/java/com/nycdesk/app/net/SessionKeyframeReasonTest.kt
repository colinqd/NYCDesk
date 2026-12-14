package com.nycdesk.app.net

import com.nycdesk.app.media.MediaHeader
import com.nycdesk.app.media.mediaPacket
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.ByteArrayInputStream

/**
 * `session.keyframe_request` 的 **reason 口径**（COL-264）。
 *
 * 为什么这一条必须单独钉住：宿主按 `reason` 决定要不要退避
 * （`native/common/include/nycdesk/media/idr_gate.hpp`）——
 *   * `Recovery` = 本端解码器**没有参考帧**（新建/重置过，或一个 IDR 都还没到）：只有 IDR 能救，
 *     宿主不许按"上一颗 IDR 之后对端收到了几帧"退避；
 *   * `Gap` = 只丢了一帧、解码器还活着：这条**该**受退避约束，否则弱网里每丢一帧就多一颗大 IDR，
 *     链路只会更糟。
 *
 * 两个方向写反都很难在真机上看见：全发 `Recovery` 是"宿主的退避被悄悄关掉"（弱网更糟），
 * 全发 `Gap` 是"换过解码器之后等不到 IDR"（锁屏回来永久黑，正是本 bug 的现场）。
 * 所以断言的是**线上那一条 JSON**，不是本端计数器。
 */
class SessionKeyframeReasonTest {

    @Test
    fun `解码闸门在等 IDR（没有参考帧）时必须报 Recovery`() {
        val out = RecordingOutput()
        val client = SessionClient("127.0.0.1", 1, timeoutMs = 500, pinHex = null)
        try {
            client.attachStreamsForTest(out, ByteArrayInputStream(ByteArray(0)))
            client.onDecoderWaitingForIdr()
            waitUntil("keyframe_request 落到写线程上") { out.payloads.isNotEmpty() }
            assertEquals("没有参考帧的那条路只能报 Recovery", listOf("Recovery"), Reasons.of(out))
        } finally {
            client.close()
        }
    }

    @Test
    fun `只丢了一帧（解码器还活着）时报 Gap，不许冒充 Recovery`() {
        val out = RecordingOutput()
        val client = SessionClient("127.0.0.1", 1, timeoutMs = 500, pinHex = null)
        try {
            // 45 号帧先完整到达（水位线 = 45），随后 44 号关键帧只到了首片（fragTotal=2），
            // 再来一条消息触发 prune → 44 号被判"被对端越过"，而它带着 Keyframe 位。
            // 号差必须小于 Assembler 的 restartGap（30），否则会被当成"对端换了编码器、序号重来"
            // 而重置水位线 —— 那是另一条判据。
            val complete = mediaPacket(45, 0, 1, byteArrayOf(9), flags = MediaHeader.FLAG_ENDOFFRAME)
            val stale = mediaPacket(44, 0, 2, byteArrayOf(1, 2), flags = MediaHeader.FLAG_KEYFRAME)
            val trigger = mediaPacket(46, 0, 1, byteArrayOf(7), flags = MediaHeader.FLAG_ENDOFFRAME)
            val inbound = Framing.appendFrame(complete) + Framing.appendFrame(stale) +
                Framing.appendFrame(trigger)
            client.attachStreamsForTest(out, ByteArrayInputStream(inbound))
            client.onFrame = { }
            client.readEcho()
            assertTrue("夹具没造出丢关键帧，下面的断言会变成假绿", client.droppedKeyframes >= 1)
            waitUntil("keyframe_request 落到写线程上") { out.payloads.isNotEmpty() }
            assertEquals("丢帧那条路只能报 Gap", listOf("Gap"), Reasons.of(out))
        } finally {
            client.close()
        }
    }

    /**
     * 摄像头那一路（`stream_id=1`）的关键帧被丢：必须为**这一路**要一颗 IDR（NYCD-256）。
     *
     * 改前这一步被刻意压着不发（宿主的 `keyframe_request` 不分派 `stream_id`，为摄像头要来的
     * 是桌面那颗 1080p IDR，摄像头照旧冻着）。宿主按流分派之后，压着不发就只剩一个结果：
     * 摄像头断链之后永久等下一个 GOP —— 而现场正是「宿主 fps=15、主控端小窗一片黑」。
     */
    @Test
    fun `摄像头流丢了关键帧时必须为这一路要 IDR（stream_id=1）`() {
        val out = RecordingOutput()
        val client = SessionClient("127.0.0.1", 1, timeoutMs = 500, pinHex = null)
        try {
            // 与桌面那条用例同一个形状，只把流号换成 1：45 号帧先完整到达（水位线 = 45），
            // 44 号关键帧只到首片，46 号到达触发 prune → 44 号被判「被对端越过」。
            val complete = mediaPacket(
                45, 0, 1, byteArrayOf(9), flags = MediaHeader.FLAG_ENDOFFRAME, streamId = 1,
            )
            val stale = mediaPacket(
                44, 0, 2, byteArrayOf(1, 2), flags = MediaHeader.FLAG_KEYFRAME, streamId = 1,
            )
            val trigger = mediaPacket(
                46, 0, 1, byteArrayOf(7), flags = MediaHeader.FLAG_ENDOFFRAME, streamId = 1,
            )
            val inbound = Framing.appendFrame(complete) + Framing.appendFrame(stale) +
                Framing.appendFrame(trigger)
            client.attachStreamsForTest(out, ByteArrayInputStream(inbound))
            client.onCameraFrame = { }
            client.readEcho()
            assertTrue("夹具没造出摄像头那一路的帧，下面的断言会变成假绿", client.cameraFrames >= 1)
            waitUntil("摄像头那一路的 keyframe_request 落到写线程上") { out.payloads.isNotEmpty() }
            assertEquals("摄像头丢关键帧只能报 Gap", listOf("Gap"), Reasons.of(out))
            assertEquals("这颗 IDR 必须指向摄像头那一路", listOf(1), StreamIds.of(out))
        } finally {
            client.close()
        }
    }

    /** 摄像头解码器在等 IDR：请求要带 `stream_id=1`，reason 只能是 Recovery（NYCD-256）。 */
    @Test
    fun `摄像头解码器等 IDR 时请求要指向 stream_id=1`() {
        val out = RecordingOutput()
        val client = SessionClient("127.0.0.1", 1, timeoutMs = 500, pinHex = null)
        try {
            client.attachStreamsForTest(out, ByteArrayInputStream(ByteArray(0)))
            client.onCameraWaitingForIdr()
            waitUntil("摄像头那一路的 keyframe_request 落到写线程上") { out.payloads.isNotEmpty() }
            assertEquals("摄像头解码器没有参考帧，只能报 Recovery", listOf("Recovery"), Reasons.of(out))
            assertEquals("这颗 IDR 必须指向摄像头那一路", listOf(1), StreamIds.of(out))
        } finally {
            client.close()
        }
    }

    /** 从写出去的帧里取 `stream_id`（夹具只发这一族消息，所以逐条取即可）。 */
    private object StreamIds {
        private val STREAM = Regex("\"stream_id\"\\s*:\\s*(\\d+)")

        fun of(out: RecordingOutput): List<Int> =
            out.payloads.map { payload ->
                STREAM.find(payload)?.groupValues?.get(1)?.toInt()
                    ?: throw AssertionError("这不是一条 keyframe_request：$payload")
            }
    }

    /** 从写出去的帧里取 `reason`（夹具只发这一族消息，所以逐条取即可）。 */
    private object Reasons {
        private val REASON = Regex("\"reason\"\\s*:\\s*\"([A-Za-z]+)\"")

        fun of(out: RecordingOutput): List<String> =
            out.payloads.map { payload ->
                REASON.find(payload)?.groupValues?.get(1)
                    ?: throw AssertionError("这不是一条 keyframe_request：$payload")
            }
    }
}
