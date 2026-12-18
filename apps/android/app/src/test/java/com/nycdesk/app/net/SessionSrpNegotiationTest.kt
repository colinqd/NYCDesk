package com.nycdesk.app.net

import org.junit.Assert.*
import org.junit.Test
import java.net.ServerSocket
import java.net.Socket
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import kotlin.concurrent.thread

/**
 * SRP 等待期「对端到底要不要配对」的判别（2026-11-30 P0）。
 *
 * 为什么必须有一条真 socket 的用例：这条判据的输入是**线上先到哪一帧**，纯函数测不出来。
 * 现场事故的形态是"被控端要求配对、主控端没发 SRP，两端各等 10 秒"；如果判别写错方向，
 * 要么把要求配对的会话当成"不需要"（安全问题），要么把不要求配对的会话拖成超时（P0 复发）。
 *
 * R-12 之后，手里有码的会话只有一条路：拿到 auth_challenge 并验完 M2。任何先到的业务帧都
 * 按"对面不是那台在等配对的被控端"处理——断开 + AUTH_FAILED，不再有"放行一次未认证会话"的分支。
 *
 * 假宿主走明文（`pinHex = null`，只有单测会这样），帧格式与真被控端一致：
 * `[u32 LE 长度][payload]`。
 */
class SessionSrpNegotiationTest {

    private companion object {
        /** 宿主推的统计帧：握手完成前出现它就是"对面不是那台在等配对的被控端"。 */
        const val STATS = """{"fps":30,"bitrate_kbps":8000,"target_kbps":1434,"target_fps":15}"""

        /** 一帧结构合法的 auth_challenge（放在业务帧之后，证明顺序不会被"后来者"救回来）。 */
        const val AUTH_CHALLENGE = """{"method":"nycdesk-srp-6a","group":"2048","salt":"AAAA","server_B":"AAAA"}"""
    }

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

    /**
     * R-12：有配对码时「先到一帧业务消息」不是"对端不需要配对"，而是这次连接不可信。
     *
     * 以前这条顺序被判成 `NotRequired` 并放行——无 pin 时身份只剩 SRP，中间人抢先回一帧
     * 任意 JSON 就能让本端跳过认证。现在的判据是断开 + AUTH_FAILED，且**关链在客户端自己**
     * （不是"交给调用方记得关"）：这里的断言全在假端那一侧观察——它必须看到链路被关，
     * 而不是看到"客户端继续发话"。
     */
    @Test
    fun hostTrafficBeforeChallengeIsAuthFailureAndTheClientHangsUp() {
        val hungUp = AtomicBoolean(false)
        val extraFrames = AtomicInteger(0)
        val scriptDone = CountDownLatch(1)
        withFakeHost(
            serverScript = { socket ->
                try {
                    SrpHostScript.readText(socket.getInputStream()) // 吃掉客户端的 hello
                    SrpHostScript.write(socket, STATS)
                    Thread.sleep(200)
                    // 先发业务帧、**再**摆出真挑战：顺序不该被"后来者"救回来。
                    runCatching { SrpHostScript.write(socket, AUTH_CHALLENGE) }
                    // 之后客户端不许再发任何非空帧；等它自己关链（沉默不算断开）。
                    socket.soTimeout = 1_500
                    SrpHostScript.readText(socket.getInputStream())?.let { extraFrames.incrementAndGet() }
                    hungUp.set(SrpHostScript.awaitEof(socket, 1_500))
                } finally {
                    scriptDone.countDown()
                }
            },
        ) { client ->
            val result = client.srpHandshake("123456", timeoutMs = 3_000)
            assertTrue("必须报失败而不是放行，实际 $result", result is SessionClient.SrpResult.Failed)
            val reason = (result as SessionClient.SrpResult.Failed).reason
            assertTrue("失败原因必须指向 AUTH_FAILED，实际：$reason", reason.contains("AUTH_FAILED"))
            assertTrue("必须是可分类的降级标记，实际：$reason", reason.contains(SessionClient.SRP_DOWNGRADE))
            // 关链之后写路径是终态：输入帧连"排队"都排不进去。
            client.sendKey(30, down = true)
            assertTrue("假端脚本必须跑完才有结论", scriptDone.await(5, TimeUnit.SECONDS))
            assertTrue("客户端必须自己关链（不是沉默）", hungUp.get())
            assertEquals("关链后不许再有输入帧出去", 0, extraFrames.get())
        }
    }

    @Test
    fun challengeTakesTheSrpPath() {
        // 要求配对的宿主：第一条消息就是 auth_challenge。这里故意给一个**不支持**的 method，
        // 于是客户端必然进 SRP 分支并报 Failed —— 这正好证明"没有把它当成不需要配对"。
        withFakeHost(
            serverScript = { socket ->
                SrpHostScript.readText(socket.getInputStream())
                SrpHostScript.write(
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
                SrpHostScript.readText(socket.getInputStream())
                Thread.sleep(1_500)
            },
        ) { client ->
            val result = client.srpHandshake("123456", timeoutMs = 1_000)
            assertTrue("期望 Failed，实际 $result", result is SessionClient.SrpResult.Failed)
        }
    }

    /** 收集 srpHandshake 打出来的所有配对码日志行，跑完复原出口（它是进程级的测试接缝）。 */
    private fun captureSrpCodeLog(block: (MutableList<String>) -> Unit) {
        val lines = mutableListOf<String>()
        val previous = SessionClient.srpCodeLogSink
        SessionClient.srpCodeLogSink = { lines.add(it) }
        try {
            block(lines)
        } finally {
            SessionClient.srpCodeLogSink = previous
        }
    }

    /**
     * R-13：**成功**的握手不许在日志里留下指纹。
     *
     * 6 位配对码只有 10^6 种，`sha8` 就是它的 32 位摘要前缀——拿到一份开发/CI 日志
     * 就能离线还原出码本身。成功路径只需要长度（判定"两端规范化一不一样"的第一刀）。
     */
    @Test
    fun successfulHandshakeLeavesNoCodeFingerprint() {
        captureSrpCodeLog { lines ->
            withFakeHost(serverScript = { socket -> SrpHostScript.serve(socket, "123456") }) { client ->
                val result = client.srpHandshake("123456", timeoutMs = 3_000)
                assertTrue("假宿主跑完了真 SRP，期望 Ok，实际 $result", result is SessionClient.SrpResult.Ok)
            }
            assertTrue("必须留下长度那一行：$lines", lines.any { it == "srp_code canonical_len=6" })
            assertFalse("成功路径不许打指纹：$lines", lines.any { it.contains("sha8=") })
        }
    }

    /**
     * 失败路径同样**不打**指纹（R-13 人审 low ③）：App 里没有"临时开一下"的入口
     * （宿主的 `--log-code-digest` 那种），所以不留这条路径——失败日志给长度与原因就够定位；
     * 真要跨端比口令规范化口径，用宿主/信令那一侧的开关。
     */
    @Test
    fun failedHandshakeKeepsDiagnosisWithoutFingerprint() {
        captureSrpCodeLog { lines ->
            withFakeHost(serverScript = { socket -> SrpHostScript.serve(socket, "654321") }) { client ->
                val result = client.srpHandshake("123456", timeoutMs = 3_000)
                assertTrue("码不匹配必须失败，实际 $result", result is SessionClient.SrpResult.Failed)
            }
            assertTrue(
                "失败路径必须留下长度与原因：$lines",
                lines.any { it.startsWith("srp_code_failed canonical_len=6 result=") },
            )
            assertFalse("失败路径也不许打指纹：$lines", lines.any { it.contains("sha8=") })
        }
    }
}
