package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.InputStream
import java.net.ServerSocket
import java.net.Socket
import kotlin.concurrent.thread

/**
 * SRP 等待期「对端到底要不要配对」的判别（2026-11-30 P0）。
 *
 * 为什么必须有一条真 socket 的用例：这条判据的输入是**线上先到哪一帧**，纯函数测不出来。
 * 现场事故的形态是"被控端要求配对、主控端没发 SRP，两端各等 10 秒"；如果判别写错方向，
 * 要么把要求配对的会话当成"不需要"（安全问题），要么把不要求配对的会话拖成超时（P0 复发）。
 *
 * 假宿主走明文（`pinHex = null`，只有单测会这样），帧格式与真被控端一致：
 * `[u32 LE 长度][payload]`。
 */
class SessionSrpNegotiationTest {

    private fun withFakeHost(
        serverScript: (Socket) -> Unit,
        clientAction: (SessionClient) -> Unit,
    ) {
        val server = ServerSocket(0)
        val port = server.localPort
        val serverThread = thread(isDaemon = true) {
            val accepted = server.accept()
            try {
                serverScript(accepted)
            } finally {
                try { accepted.close() } catch (_: Exception) { }
            }
        }
        val client = SessionClient("127.0.0.1", port, timeoutMs = 2_000, pinHex = null)
        try {
            client.connect()
            clientAction(client)
        } finally {
            client.close()
            try { server.close() } catch (_: Exception) { }
            serverThread.join(3_000)
        }
    }

    /** 读一条完整帧（跳过心跳的空帧），返回 UTF-8 文本；对端关闭返回 null。 */
    private fun readFrameText(input: InputStream): String? {
        while (true) {
            val header = ByteArray(Framing.HEADER_BYTES)
            var read = 0
            while (read < header.size) {
                val n = try { input.read(header, read, header.size - read) } catch (_: Exception) { -1 }
                if (n <= 0) return null
                read += n
            }
            val length = (header[0].toLong() and 0xFF) or
                ((header[1].toLong() and 0xFF) shl 8) or
                ((header[2].toLong() and 0xFF) shl 16) or
                ((header[3].toLong() and 0xFF) shl 24)
            if (length == 0L) continue // 心跳空帧
            val payload = ByteArray(length.toInt())
            var got = 0
            while (got < payload.size) {
                val n = try { input.read(payload, got, payload.size - got) } catch (_: Exception) { -1 }
                if (n <= 0) return null
                got += n
            }
            return String(payload, Charsets.UTF_8)
        }
    }

    private fun sendFrame(socket: Socket, text: String) {
        socket.getOutputStream().write(Framing.appendFrame(text.toByteArray(Charsets.UTF_8)))
        socket.getOutputStream().flush()
    }

    @Test
    fun hostTrafficBeforeChallengeMeansSrpNotRequired() {
        // 不要求配对的宿主：握手完成前**不发任何**业务消息，直接在收到 hello 后推统计/视频。
        // 客户端必须立刻判定 NotRequired 并继续会话，而不是空等 10 秒再报"超时"。
        withFakeHost(
            serverScript = { socket ->
                readFrameText(socket.getInputStream()) // 吃掉客户端的 hello
                sendFrame(socket, """{"fps":30,"bitrate_kbps":8000,"target_kbps":1434,"target_fps":15}""")
                Thread.sleep(500)
            },
        ) { client ->
            val result = client.srpHandshake("123456", timeoutMs = 3_000)
            assertTrue("期望 NotRequired，实际 $result", result is SessionClient.SrpResult.NotRequired)
            // 顺带证明那条统计被就地消费进了自适应目标（否则面板三项还是"未启用"）。
            assertEquals(1_434, client.adaptiveTargets.kbps)
        }
    }

    @Test
    fun challengeTakesTheSrpPathInsteadOfNotRequired() {
        // 要求配对的宿主：第一条消息就是 auth_challenge。这里故意给一个**不支持**的 method，
        // 于是客户端必然进 SRP 分支并报 Failed —— 这正好证明"没有把它当成不需要配对"。
        withFakeHost(
            serverScript = { socket ->
                readFrameText(socket.getInputStream())
                sendFrame(
                    socket,
                    """{"method":"pake","salt":"AAAA","iterations":0,"server_B":"AAAA"}""",
                )
                Thread.sleep(500)
            },
        ) { client ->
            val result = client.srpHandshake("123456", timeoutMs = 3_000)
            assertTrue("期望 Failed，实际 $result", result is SessionClient.SrpResult.Failed)
            val reason = (result as SessionClient.SrpResult.Failed).reason
            assertTrue("失败原因应指向不支持的 method，实际：$reason", reason.contains("method"))
        }
    }

    @Test
    fun silenceIsAFailureNotASilentPass() {
        // 对端一声不响（端口通了但什么都不回）：必须报失败，绝不能"当成不需要配对"放行
        // —— 那会把一个可疑的链路变成一次未经认证的会话。
        withFakeHost(
            serverScript = { socket ->
                readFrameText(socket.getInputStream())
                Thread.sleep(1_500)
            },
        ) { client ->
            val result = client.srpHandshake("123456", timeoutMs = 1_000)
            assertTrue("期望 Failed，实际 $result", result is SessionClient.SrpResult.Failed)
        }
    }
}
