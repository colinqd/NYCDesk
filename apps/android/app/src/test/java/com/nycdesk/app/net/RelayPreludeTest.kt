package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.InputStream
import java.net.InetAddress
import java.net.ServerSocket
import java.net.SocketTimeoutException
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicReference

/**
 * 中继前导协议的单测：**字节顺序**、应答解释、三类失败的区分、以及"没有授权不改变直连路径"。
 *
 * 为什么这些必须是 JVM 单测而不是真机验收：
 *   - 「先 token 后 TLS」是一个**字节顺序**契约，真机上看不出来（错了也能连上，只是偶尔
 *     在 TLS 阶段卡死或把 PAIRED 当数据）。这里用假中继逐字节断言；
 *   - 「没有授权就直连」与「授权过期不许悄悄回落直连」是两条方向相反的判据，只有把
 *     [RelayPolicy] 单独钉住才能证明它们同时成立。
 *
 * 夹具的口径来自**生产者那一侧**：前导字符串与 `native/common/src/transport/relay_prelude.cpp`
 * 的 `FormatRelayPrelude`、应答行与 `server/signaling/internal/relay/relay.go` 的
 * preludeOK/preludePaired/preludeError 常量逐字对齐（不是这里另写一份"看起来对"的格式）。
 */
class RelayPreludeTest {

    private fun endpoint(
        port: Int,
        expiresAtMs: Long = 0L,
        sessionId: String = "sess-42",
        token: String = "nrt1.payload.sig",
    ) = RelayEndpoint(
        addr = "127.0.0.1",
        port = port,
        token = token,
        sessionId = sessionId,
        expiresAtMs = expiresAtMs,
    )

    // ------------------------------------------------------------------
    // 线格式：与 native FormatRelayPrelude 逐字节相同
    // ------------------------------------------------------------------

    @Test
    fun prelude_isMagicRoleSessionTicketInOneLine() {
        val line = RelayPrelude.format(endpoint(8443))
        assertEquals("NYCDESK-RELAY/1 viewer sess-42 nrt1.payload.sig\n", line)
        // 四段 + 结尾换行：中继按空白切分，多一个字段就整体解析失败。
        assertEquals(4, line.trim().split(" ").size)
        assertTrue(line.endsWith("\n"))
    }

    @Test
    fun parseReply_mapsOkPairedAndError() {
        val ok = RelayPrelude.parseReply("OK sess-42\n")
        assertTrue(ok is RelayPrelude.Reply.Ok)
        assertEquals("sess-42", (ok as RelayPrelude.Reply.Ok).sessionId)

        assertEquals(RelayPrelude.Reply.Paired, RelayPrelude.parseReply("PAIRED\r\n"))

        val err = RelayPrelude.parseReply("ERR replay")
        assertTrue(err is RelayPrelude.Reply.Rejected)
        assertEquals("replay", (err as RelayPrelude.Reply.Rejected).reason)

        // 不认识的行必须被丢弃而不是当成失败：中继未来多发一行说明不该变成硬中断。
        assertEquals(RelayPrelude.Reply.Unknown, RelayPrelude.parseReply("HELLO world"))
        assertEquals(RelayPrelude.Reply.Unknown, RelayPrelude.parseReply(""))
    }

    // ------------------------------------------------------------------
    // 字节顺序：前导行先于任何 TLS 字节，PAIRED 之后紧接 0x16（ClientHello）
    // ------------------------------------------------------------------

    @Test
    fun dial_sendsPreludeFirstThenTlsClientHello() {
        val preludeSeen = AtomicReference<String>()
        val firstByteAfterPairing = AtomicReference<Int>()
        val failure = AtomicReference<Throwable>()
        val ready = CountDownLatch(1)

        val server = ServerSocket(0, 1, InetAddress.getByName("127.0.0.1"))
        val serverThread = Thread {
            try {
                server.accept().use { socket ->
                    socket.soTimeout = 5_000
                    val input = socket.getInputStream()
                    preludeSeen.set(readLine(input))
                    socket.getOutputStream().apply {
                        write("OK sess-42\n".toByteArray())
                        write("PAIRED\n".toByteArray())
                        flush()
                    }
                    ready.countDown()
                    // PAIRED 之后的第一批字节必须是 TLS 握手记录（0x16 = handshake），
                    // 不是帧、不是第二行前导。读一个字节就够证明顺序。
                    firstByteAfterPairing.set(input.read())
                }
            } catch (e: Throwable) {
                failure.set(e)
                ready.countDown()
            }
        }.apply { isDaemon = true; start() }

        try {
            val client = SessionClient(
                "127.0.0.1",
                1,
                timeoutMs = 5_000,
                pinHex = "1".repeat(64),
                relay = endpoint(server.localPort),
            )
            // TLS 会失败（假中继不握手），但"前导 → TLS"的顺序在服务端已经断言完了。
            try {
                client.connect()
            } catch (_: Exception) {
            } finally {
                client.close()
            }
            assertTrue("假中继线程没有跑完", ready.await(5, TimeUnit.SECONDS))
            assertNull("假中继线程失败：${failure.get()?.message}", failure.get())
            assertEquals(
                "NYCDESK-RELAY/1 viewer sess-42 nrt1.payload.sig",
                preludeSeen.get(),
            )
            assertEquals(0x16, firstByteAfterPairing.get())
        } finally {
            try { server.close() } catch (_: Exception) { }
            serverThread.join(1_000)
        }
    }

    // ------------------------------------------------------------------
    // 三类失败必须分得清（否则用户会一直重试一张废票）
    // ------------------------------------------------------------------

    @Test
    fun expiredGrant_failsBeforeAnyTcpConnect() {
        // 拨到 127.0.0.1:1 必然是 RELAY_UNAVAILABLE；这里拿到 GrantExpired 就证明
        // 过期判定发生在**拨号之前**（票过期时根本不该产生一次连接尝试）。
        val started = System.currentTimeMillis()
        val error = expectRelayError { RelayPrelude.dial(endpoint(1, expiresAtMs = 1_000L), 500, nowMs = 2_000L) }
        assertTrue("必须是 GrantExpired，实际 ${error.javaClass.simpleName}", error is RelayException.GrantExpired)
        assertEquals("RELAY_GRANT_EXPIRED", error.code)
        assertTrue("过期判定不该等网络超时", System.currentTimeMillis() - started < 1_000)
    }

    @Test
    fun relayErrorExpired_isReportedAsGrantExpiredNotRejected() {
        // 中继回 ERR expired 与本地判过期是同一个处置（重新申请授权），必须是同一个码。
        val error = expectRelayError {
            RelayPrelude.dial(endpoint(fakeRelay { "ERR expired\n" }), 3_000)
        }
        assertTrue(error is RelayException.GrantExpired)
        assertEquals("RELAY_GRANT_EXPIRED", error.code)
    }

    @Test
    fun relayErrorReplay_isReportedAsRejectedWithReason() {
        val error = expectRelayError {
            RelayPrelude.dial(endpoint(fakeRelay { "ERR replay\n" }), 3_000)
        }
        assertTrue("必须是 Rejected，实际 ${error.javaClass.simpleName}", error is RelayException.Rejected)
        assertEquals("RELAY_REJECTED", error.code)
        assertEquals("replay", (error as RelayException.Rejected).reason)
        // 文案要说清"为什么不能重试"，而不是一句"连接失败"。
        assertTrue(error.message!!.contains("已经被用过"))
    }

    @Test
    fun unreachableRelay_isReportedAsUnavailableNotTimeout() {
        val closedPort = ServerSocket(0, 1, InetAddress.getByName("127.0.0.1")).use { it.localPort }
        val error = expectRelayError { RelayPrelude.dial(endpoint(closedPort), 2_000) }
        assertTrue("必须是 Unavailable，实际 ${error.javaClass.simpleName}", error is RelayException.Unavailable)
        assertEquals("RELAY_UNAVAILABLE", error.code)
        // 这是唯一可重试的一类：文案不能与"票废了"混在一起。
        assertTrue(error.message!!.contains("中继暂不可用"))
    }

    @Test
    fun pairedWithoutOk_isRejected() {
        // 没鉴权就 PAIRED：对面不是中继，或协议版本差得离谱。在这种流上做 TLS 等于
        // 把会话交给一个没被票据授权过的中间人。
        val error = expectRelayError {
            RelayPrelude.dial(endpoint(fakeRelay { "PAIRED\n" }), 3_000)
        }
        assertTrue(error is RelayException.Rejected)
        assertEquals("paired_before_ok", (error as RelayException.Rejected).reason)
    }

    @Test
    fun incompleteGrant_isRejectedBeforeDial() {
        val error = expectRelayError {
            RelayPrelude.dial(RelayEndpoint(addr = "", port = 8443, token = "t", sessionId = "s"), 500)
        }
        assertTrue(error is RelayException.Rejected)
        assertEquals("grant_incomplete", (error as RelayException.Rejected).reason)
    }

    // ------------------------------------------------------------------
    // 回落判据：没有授权 = 直连（既有行为）；授权过期 = 明确失败（不静默回落）
    // ------------------------------------------------------------------

    @Test
    fun noGrant_keepsTheDirectPath() {
        assertEquals(RelayPolicy.Decision.Direct, RelayPolicy.decide(null, nowMs = 1_000))
    }

    @Test
    fun validGrant_goesViaRelay() {
        val decision = RelayPolicy.decide(endpoint(8443, expiresAtMs = 10_000), nowMs = 1_000)
        assertTrue(decision is RelayPolicy.Decision.ViaRelay)
        assertEquals(8443, (decision as RelayPolicy.Decision.ViaRelay).endpoint.port)
    }

    @Test
    fun expiredGrant_isNotSilentlyDowngradedToDirect() {
        // 这条是**方向相反**的判据：过期时绝不许返回 Direct。静默降级会让用户在外面
        // 看到一次直连超时，而真正的原因（票废了）被吞掉。
        val error = expectRelayError {
            RelayPolicy.decide(endpoint(8443, expiresAtMs = 500), nowMs = 1_000)
        }
        assertTrue(error is RelayException.GrantExpired)
    }

    @Test
    fun grantWithoutExpiry_isTreatedAsUsable() {
        // 服务器没填 expires_at_ms（旧服务端）= 不判过期，由中继的 ERR expired 兜底。
        val decision = RelayPolicy.decide(endpoint(8443, expiresAtMs = 0), nowMs = Long.MAX_VALUE / 2)
        assertTrue(decision is RelayPolicy.Decision.ViaRelay)
    }

    // ------------------------------------------------------------------
    // 直连路径：没有授权时一个前导字节都不发（既有行为一行未改）
    // ------------------------------------------------------------------

    @Test
    fun directPath_sendsNothingBeforeTls() {
        val sawBytes = AtomicReference<Boolean>(false)
        val accepted = CountDownLatch(1)
        val server = ServerSocket(0, 1, InetAddress.getByName("127.0.0.1"))
        val serverThread = Thread {
            try {
                server.accept().use { socket ->
                    accepted.countDown()
                    socket.soTimeout = 300
                    val input = socket.getInputStream()
                    sawBytes.set(try {
                        input.read()
                        true
                    } catch (_: SocketTimeoutException) {
                        false
                    })
                }
            } catch (_: Exception) {
                accepted.countDown()
            }
        }.apply { isDaemon = true; start() }

        try {
            // pinHex = null：单测里的明文路径（假 host 没有证书）。直连时 TCP 建起来之后
            // 客户端**不主动说任何话**，等 TLS/心跳；中继路径则必须立刻发前导行。
            val client = SessionClient("127.0.0.1", server.localPort, timeoutMs = 2_000)
            client.connect()
            try {
                assertTrue(accepted.await(3, TimeUnit.SECONDS))
                assertFalse("直连路径不该发送任何前导字节", sawBytes.get())
                assertFalse("没有授权时 viaRelay 必须是 false", client.viaRelay)
            } finally {
                client.close()
            }
        } finally {
            try { server.close() } catch (_: Exception) { }
            serverThread.join(1_000)
        }
    }

    @Test
    fun relayPath_reportsViaRelayOnTheClient() {
        // 明文 + 中继：前导跑通之后 connect() 成功，客户端必须如实标记"这条会话走中继"。
        val server = ServerSocket(0, 1, InetAddress.getByName("127.0.0.1"))
        val serverThread = Thread {
            try {
                server.accept().use { socket ->
                    val input = socket.getInputStream()
                    readLine(input)
                    socket.getOutputStream().apply {
                        write("OK sess-42\n".toByteArray())
                        write("PAIRED\n".toByteArray())
                        flush()
                    }
                    // 保持连接直到客户端关闭：读一行（客户端不会发），超时后自然退出。
                    socket.soTimeout = 2_000
                    try { readLine(input) } catch (_: Exception) { }
                }
            } catch (_: Exception) {
            }
        }.apply { isDaemon = true; start() }

        try {
            val client = SessionClient(
                "127.0.0.1",
                1,
                timeoutMs = 2_000,
                relay = endpoint(server.localPort),
            )
            client.connect()
            try {
                assertTrue("走完前导必须标记为中继", client.viaRelay)
                assertNull("明文路径没有 TLS 元数据", client.negotiatedProtocol)
            } finally {
                client.close()
            }
        } finally {
            try { server.close() } catch (_: Exception) { }
            serverThread.join(1_000)
        }
    }

    // ------------------------------------------------------------------
    // 夹具
    // ------------------------------------------------------------------

    /** 起一个只回一句话的假中继，返回它的端口。脚本在客户端拨上来后立即执行。 */
    private fun fakeRelay(reply: () -> String): Int {
        val server = ServerSocket(0, 1, InetAddress.getByName("127.0.0.1"))
        Thread {
            try {
                server.accept().use { socket ->
                    readLine(socket.getInputStream())
                    socket.getOutputStream().apply {
                        write(reply().toByteArray())
                        flush()
                    }
                    // 给客户端时间读完再关：关得太早会变成 eof_before_paired，
                    // 把"中继回了 ERR"掩盖成"连接断了"。
                    Thread.sleep(200)
                }
            } catch (_: Exception) {
            } finally {
                try { server.close() } catch (_: Exception) { }
            }
        }.apply { isDaemon = true; start() }
        return server.localPort
    }

    private fun readLine(input: InputStream): String {
        val out = StringBuilder()
        while (true) {
            val byte = input.read()
            if (byte < 0 || byte == '\n'.code) break
            out.append(byte.toChar())
        }
        return out.toString().trimEnd('\r')
    }

    private fun expectRelayError(block: () -> Unit): RelayException {
        try {
            block()
        } catch (e: RelayException) {
            return e
        }
        throw AssertionError("应当抛 RelayException")
    }
}
