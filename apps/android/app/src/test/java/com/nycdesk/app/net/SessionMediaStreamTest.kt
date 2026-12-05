package com.nycdesk.app.net

import com.nycdesk.app.media.MediaHeader
import com.nycdesk.app.media.mediaPacket
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.ByteArrayInputStream

/**
 * 会话里**两条**视频流的分流（用户 2026-12-05：底栏加「摄像头」开关）。
 *
 * 为什么这条是必须的：协议里摄像头是**第二路流**（`stream_id=1`，桌面是 0），两路的
 * `frame_id` 各自从 0 起。改前 Android 只有一个组帧器、且它按 `frame_id` 索引分片 —— 于是
 * 一开摄像头，两路的同号帧就会彼此吃分片：轻则整帧被判「片数突变」丢弃（画面卡），重则把
 * 摄像头的 NAL 拼进桌面帧里（花屏）。这不是「画面上多一个小窗」的问题，是**桌面画面直接坏掉**。
 *
 * 夹具来自 [mediaPacket]（20 字节头的唯一一份），这里只造两种流号的包，不重写头格式。
 */
class SessionMediaStreamTest {

    private fun clientWith(input: java.io.InputStream): SessionClient =
        SessionClient("127.0.0.1", 1, timeoutMs = 500, pinHex = null).also {
            it.attachStreamsForTest(RecordingOutput(), input)
        }

    /** 把若干媒体包装成一条 TCP 字节流（[Framing] 是唯一的 framing 实现）。 */
    private fun wire(vararg packets: ByteArray): java.io.InputStream {
        val out = java.io.ByteArrayOutputStream()
        for (p in packets) out.write(Framing.appendFrame(p))
        return ByteArrayInputStream(out.toByteArray())
    }

    @Test
    fun `两路流用同一个 frame_id 也不许串——桌面帧只进桌面回调，摄像头帧只进摄像头回调`() {
        // 同一个 frame_id、同一片数：单组装器会把它们当成「同一帧的第 0 片重复到达」。
        val desktop = mediaPacket(1, 0, 1, "DESKTOP".toByteArray(), streamId = 0)
        val camera = mediaPacket(1, 0, 1, "CAMERA".toByteArray(), streamId = 1)
        val client = clientWith(wire(desktop, camera))
        val gotDesktop = mutableListOf<String>()
        val gotCamera = mutableListOf<String>()
        try {
            client.onFrame = { gotDesktop += String(it.annexB) }
            client.onCameraFrame = { gotCamera += String(it.annexB) }
            client.readEcho()
            assertEquals("桌面这一路只能收到桌面帧", listOf("DESKTOP"), gotDesktop)
            assertEquals("摄像头这一路只能收到摄像头帧", listOf("CAMERA"), gotCamera)
        } finally {
            client.close()
        }
    }

    @Test
    fun `多片交错到达时两路各自成套——不是把对端的片拼进来`() {
        val desktop1 = mediaPacket(7, 0, 2, byteArrayOf(1, 2), streamId = 0)
        val camera1 = mediaPacket(7, 0, 2, byteArrayOf(101, 102), streamId = 1)
        val desktop2 = mediaPacket(7, 1, 2, byteArrayOf(3), streamId = 0)
        val camera2 = mediaPacket(7, 1, 2, byteArrayOf(103), streamId = 1)
        val client = clientWith(wire(desktop1, camera1, desktop2, camera2))
        val gotDesktop = mutableListOf<ByteArray>()
        val gotCamera = mutableListOf<ByteArray>()
        try {
            client.onFrame = { gotDesktop += it.annexB }
            client.onCameraFrame = { gotCamera += it.annexB }
            client.readEcho()
            assertEquals(1, gotDesktop.size)
            assertEquals(1, gotCamera.size)
            assertTrue(
                "桌面帧只能由桌面那两片拼成：${gotDesktop[0].toList()}",
                gotDesktop[0].contentEquals(byteArrayOf(1, 2, 3)),
            )
            assertTrue(
                "摄像头帧只能由摄像头那两片拼成：${gotCamera[0].toList()}",
                gotCamera[0].contentEquals(byteArrayOf(101, 102, 103)),
            )
        } finally {
            client.close()
        }
    }

    @Test
    fun `不认识流号的帧既不进桌面也不进摄像头，而且被计数`() {
        val weird = mediaPacket(1, 0, 1, "X".toByteArray(), streamId = 7)
        val client = clientWith(wire(weird))
        var desktop = 0
        var camera = 0
        try {
            client.onFrame = { desktop++ }
            client.onCameraFrame = { camera++ }
            client.readEcho()
            assertEquals("越界流号不许进桌面解码器", 0, desktop)
            assertEquals("越界流号也不许冒充摄像头", 0, camera)
            assertEquals("必须计入 droppedStream（用户看不到画面时要能查）", 1, client.droppedStream)
        } finally {
            client.close()
        }
    }

    @Test
    fun `摄像头这一路没人接时也必须组帧后丢弃，绝不静默混进桌面`() {
        val desktop = mediaPacket(3, 0, 1, "D".toByteArray(), streamId = 0)
        val camera = mediaPacket(3, 0, 1, "C".toByteArray(), flags = MediaHeader.FLAG_KEYFRAME, streamId = 1)
        val client = clientWith(wire(desktop, camera))
        val gotDesktop = mutableListOf<String>()
        try {
            // 故意不设 onCameraFrame：这一版没有预览窗口，帧就是没人要。
            client.onFrame = { gotDesktop += String(it.annexB) }
            client.readEcho()
            assertEquals(listOf("D"), gotDesktop)
            assertFalse("没人要的摄像头帧不许让桌面这一路变坏", gotDesktop.any { it.contains("C") })
        } finally {
            client.close()
        }
    }
}
