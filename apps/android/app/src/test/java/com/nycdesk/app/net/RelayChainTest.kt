package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.Closeable
import java.io.InputStream
import java.net.ConnectException
import java.net.InetAddress
import java.net.NoRouteToHostException
import java.net.ServerSocket
import java.net.Socket
import java.net.SocketException
import java.net.SocketTimeoutException
import java.net.UnknownHostException
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.atomic.AtomicInteger

/**
 * 中继**拨哪里**（NYCD-159 客户端侧，2026-12-07 现场）。
 *
 * 现场事实：服务端把中继广告成它自己的全局 IPv6，用户在 5G 上没有到它的路由 →
 * `RELAY_UNAVAILABLE / NoRouteToHostException`，而**同一次会话的信令**刚刚经
 * `<信令主机>:<入口端口>` 连通过。所以判据是三条：
 *   1. 广告地址只是候选①，候选② 是信令入口（我们自己验证过的那条路）；
 *   2. IPv6 字面量没有路由时必须**秒失败**并换下一个，不许把 10 秒预算耗在上面；
 *   3. 两个都不通时，reason 里必须逐个列出地址与失败类型 —— 只说"连不上"用户无从处置。
 *
 * 票据类的拒绝（replay/superseded/bad_token/role_taken/pair_timeout）**不**换地址重投：
 * 那张票已经在真中继上被消费或作废，换个地址再送一次只会再被拒，还可能触发 replay 防护。
 */
class RelayChainTest {

    private fun grant(
        addr: String = "aisvr.asia",
        port: Int = 8443,
        sessionId: String = "android-1765000000000",
    ) = RelayEndpoint(
        addr = addr,
        port = port,
        token = "nrt1.payload.sig",
        sessionId = sessionId,
        expiresAtMs = System.currentTimeMillis() + 60_000,
    )

    // ---------------- 候选链本身 ----------------

    @Test
    fun `候选链：广告地址在前、信令入口在后，去重并丢掉一定不可达的字面量`() {
        val v6 = grant(addr = "2408:8215:f1c:8980:c5a:b89a:7593:afd6")
        assertEquals(
            listOf(
                RelayTargets.Candidate("2408:8215:f1c:8980:c5a:b89a:7593:afd6", 8443),
                RelayTargets.Candidate("aisvr.asia", 8443),
            ),
            RelayTargets.chain(v6, "aisvr.asia", 8443),
        )
        // 广告地址就是信令入口：只留一个（第二次拨的是同一条路，不叫候选）。
        assertEquals(1, RelayTargets.chain(grant(addr = "aisvr.asia"), "aisvr.asia", 8443).size)
        // 链路本地与未指定地址拨它没有意义：只剩信令入口。
        assertEquals(
            listOf(RelayTargets.Candidate("aisvr.asia", 8443)),
            RelayTargets.chain(grant(addr = "fe80::1"), "aisvr.asia", 8443),
        )
        assertEquals(
            listOf(RelayTargets.Candidate("aisvr.asia", 8443)),
            RelayTargets.chain(grant(addr = "::"), "aisvr.asia", 8443),
        )
    }

    // ---------------- 换目标 ----------------

    /**
     * 现场这条：广告地址是不可达的 IPv6 → 换信令入口，**成功**并留下"跳过谁"的记录。
     *
     * 怎么让它红过：把 dialAll 的候选列表截成 `targets.take(1)` → 这里拿到 Unavailable；
     * 或不再回调 onFailed → 第三条断言（记录）红。
     */
    @Test
    fun `广告地址无路由（IPv6）→ 改用信令入口成功，并记下被跳过的地址`() {
        OneLineRelay().use { relay ->
            val advertised = "2408:8215:f1c:8980:c5a:b89a:7593:afd6"
            val grant = grant(addr = advertised)
            val targets = RelayTargets.chain(grant, "127.0.0.1", relay.port)
            val skipped = CopyOnWriteArrayList<RelayTargets.Attempt>()
            val socket = RelayPrelude.dialAll(
                grant,
                targets,
                3_000,
                onFailed = { skipped += it },
                opener = { addr, port, _ ->
                    if (addr.contains(':')) {
                        throw NoRouteToHostException("no route to $addr")
                    }
                    Socket("127.0.0.1", port)
                },
            )
            socket.use { }
            assertEquals("中继被拨了一次（信令入口那条）", 1, relay.accepted.get())
            assertEquals(1, skipped.size)
            assertEquals(RelayTargets.FAIL_NO_ROUTE, skipped.single().failure)
            assertTrue("被跳过的是广告的 IPv6：${skipped.single()}", skipped.single().candidate.addr.contains("2408"))
        }
    }

    /**
     * 两个都不通：reason 里两条都要在，而且要能分辨"没有路由"与"黑洞超时"。
     *
     * 怎么让它红过：把 Unavailable 的 message 改回"连不上 $addr:$port" → 两条断言红；
     * 把 classify 全返回 other → 第一条红。
     */
    @Test
    fun `两个候选都不通 → RELAY_UNAVAILABLE 逐条列出地址与失败类型`() {
        val grant = grant(addr = "2408:8215:f1c:8980:c5a:b89a:7593:afd6")
        val targets = RelayTargets.chain(grant, "aisvr.asia", 8443)
        val failure = try {
            RelayPrelude.dialAll(
                grant,
                targets,
                1_000,
                opener = { addr, _, _ ->
                    throw if (addr.contains(':')) {
                        NoRouteToHostException("no route")
                    } else {
                        SocketTimeoutException("connect timed out")
                    }
                },
            )
            null
        } catch (e: RelayException.Unavailable) {
            e
        }
        assertNotNull(failure)
        val message = failure!!.message.orEmpty()
        assertTrue(message, message.contains("[2408:8215:f1c:8980:c5a:b89a:7593:afd6]:8443(no_route)"))
        assertTrue(message, message.contains("aisvr.asia:8443(timeout)"))
        assertEquals(2, failure.tried.size)
    }

    /**
     * 票据类拒绝不许换地址重投：换地址再送同一张票只会再被拒一次（还可能触发 replay 防护）。
     *
     * 怎么让它红过：把 `isAddressMismatch` 改成恒 true → 第二个"假中继"被拨到，断言红。
     */
    @Test
    fun `ERR replay 不换地址重投`() {
        RefusingRelay("replay").use { refusing ->
            OneLineRelay().use { second ->
                val grant = grant(addr = "127.0.0.1", port = refusing.port)
                val targets = RelayTargets.chain(grant, "127.0.0.1", second.port)
                assertEquals("两个候选必须是不同端口", 2, targets.size)
                val failure = try {
                    RelayPrelude.dialAll(
                        grant,
                        targets,
                        2_000,
                        opener = { _, port, _ -> Socket("127.0.0.1", port) },
                    )
                    null
                } catch (e: RelayException.Rejected) {
                    e
                }
                assertEquals("replay", failure?.reason)
                assertEquals("票据死掉之后不许再拨下一个地址", 0, second.accepted.get())
            }
        }
    }

    // ---------------- 分类与预算 ----------------

    @Test
    fun `失败类型是稳定词，IPv6 预算压到 3 秒`() {
        assertEquals(RelayTargets.FAIL_NO_ROUTE, RelayTargets.classify(NoRouteToHostException("x")))
        assertEquals(RelayTargets.FAIL_NO_ROUTE, RelayTargets.classify(SocketException("Network is unreachable")))
        assertEquals(RelayTargets.FAIL_TIMEOUT, RelayTargets.classify(SocketTimeoutException("x")))
        assertEquals(RelayTargets.FAIL_REFUSED, RelayTargets.classify(ConnectException("Connection refused")))
        assertEquals(RelayTargets.FAIL_DNS, RelayTargets.classify(UnknownHostException("x")))

        assertEquals(3_000, RelayTargets.connectBudgetMs(RelayTargets.Candidate("2408::1", 8443), 10_000))
        assertEquals(10_000, RelayTargets.connectBudgetMs(RelayTargets.Candidate("aisvr.asia", 8443), 10_000))

        assertTrue(RelayTargets.isAddressMismatch("bad_prelude"))
        assertTrue(RelayTargets.isAddressMismatch("eof_before_paired"))
        assertFalse(RelayTargets.isAddressMismatch("pair_timeout"))
        assertFalse(RelayTargets.isAddressMismatch("replay"))
        assertFalse(RelayTargets.isAddressMismatch("role_taken"))
    }

    @Test
    fun `tried 行的写法（IPv6 带方括号）`() {
        val line = RelayTargets.describe(
            listOf(
                RelayTargets.Attempt(RelayTargets.Candidate("2408::afd6", 8443), RelayTargets.FAIL_NO_ROUTE),
                RelayTargets.Attempt(RelayTargets.Candidate("aisvr.asia", 8443), RelayTargets.FAIL_TIMEOUT),
            ),
        )
        assertEquals("tried=[2408::afd6]:8443(no_route),aisvr.asia:8443(timeout)", line)
    }
}

/** 只说一行 `OK` + `PAIRED` 就保持连接的最小中继（只用来数"拨了几次"）。 */
private class OneLineRelay : Closeable {

    private val server = ServerSocket(0, 4, InetAddress.getByName("127.0.0.1"))
    val accepted = AtomicInteger()
    private val sockets = CopyOnWriteArrayList<Socket>()

    val port: Int get() = server.localPort

    init {
        Thread({
            while (!server.isClosed) {
                val client = try {
                    server.accept()
                } catch (_: Exception) {
                    break
                }
                accepted.incrementAndGet()
                sockets += client
                Thread({
                    try {
                        readLine(client.getInputStream())
                        client.getOutputStream().write("OK sess-1\nPAIRED\n".toByteArray(Charsets.US_ASCII))
                        client.getOutputStream().flush()
                    } catch (_: Exception) {
                    }
                }, "one-line-relay").apply { isDaemon = true; start() }
            }
        }, "one-line-relay-accept").apply { isDaemon = true; start() }
    }

    private fun readLine(input: InputStream): String {
        val builder = StringBuilder()
        while (true) {
            val byte = input.read()
            if (byte < 0 || byte == '\n'.code) break
            builder.append(byte.toChar())
        }
        return builder.toString()
    }

    override fun close() {
        try { server.close() } catch (_: Exception) { }
        sockets.forEach { try { it.close() } catch (_: Exception) { } }
    }
}

/** 连上就回一行 `ERR <reason>` 再关：用来证明"票据死掉之后不换地址重投"。 */
private class RefusingRelay(private val reason: String) : Closeable {

    private val server = ServerSocket(0, 4, InetAddress.getByName("127.0.0.1"))
    private val sockets = CopyOnWriteArrayList<Socket>()

    val port: Int get() = server.localPort

    init {
        Thread({
            while (!server.isClosed) {
                val client = try {
                    server.accept()
                } catch (_: Exception) {
                    break
                }
                sockets += client
                Thread({
                    try {
                        client.getInputStream().read(ByteArray(256))
                        client.getOutputStream().write("ERR $reason\n".toByteArray(Charsets.US_ASCII))
                        client.getOutputStream().flush()
                    } catch (_: Exception) {
                    }
                    try { client.close() } catch (_: Exception) { }
                }, "refusing-relay").apply { isDaemon = true; start() }
            }
        }, "refusing-relay-accept").apply { isDaemon = true; start() }
    }

    override fun close() {
        try { server.close() } catch (_: Exception) { }
        sockets.forEach { try { it.close() } catch (_: Exception) { } }
    }
}
