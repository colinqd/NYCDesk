package com.nycdesk.app.net

import com.nycdesk.app.net.CandidateRouting.Local
import com.nycdesk.app.protocol.Candidate
import java.io.Closeable
import java.net.InetAddress
import java.net.ServerSocket
import java.net.Socket
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.atomic.AtomicInteger
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 中继腿让位时，直连那条腿上到底发出了什么字节（COL-256）。
 *
 * 2026-12-11 真机：第一次连上，第二次失败，界面写「已经连上 192.168.110.228:7812，但它在握手时
 * 关闭了连接」。宿主侧那条根因（等会话的线程被中继配对挡住 7.2 s）由原生用例
 * `host_punch_relay_race_direct_accepted_while_relay_pairs` 钉住（`tests/native/host_punch_relay_race_test.cpp`）；
 * 这里钉的是更省事的那个猜测的**反面**：回退路径没有把中继前导写进直连 socket。
 *
 *   1. 中继腿让位（直连先成）时，直连 socket 上的第一段字节必须是 **TLS 握手记录**，绝不能是
 *      `NYCDESK-RELAY` 那一行明文；而且中继那头**一次连接都没收到**（可达的计数对端做探针 —
 *      不能用 `relayTriedLine`，那是赢家实例上的字段，直连赢时恒为空，断言永远绿）。
 *      同一条用例连做两次 —— 上一条会话刚结束就再连，就是"第二次连接"那种时序的最小复现。
 *   2. 对端 accept 之后一个字节都不回时，这次失败必须归成**连接类**（于是回落/重连逻辑会接手），
 *      而不是身份类（那会被当成"这台机器的身份变了"，NYCD-34 的老病）。顺带把本端真实的
 *      握持预算量出来 —— 它今天来自 socket 的 SO_TIMEOUT，不是某处写死的"6 秒"。
 */
class SessionRelayWaitTest {

    private fun candidate(port: Int) =
        Candidate(addr = "127.0.0.1", port = port, proto = "tcp", kind = "host", priority = 100)

    private fun planFor(port: Int, relayPort: Int?) = SessionPath.plan(
        CandidateRouting.plan(listOf(candidate(port)), listOf(Local("127.0.0.1", 8))),
        relayPort?.let { relay ->
            RelayEndpoint(
                addr = "127.0.0.1",
                port = relay,
                token = "nrt1.payload.sig",
                sessionId = "android-1796953545294",
                expiresAtMs = System.currentTimeMillis() + 60_000,
            )
        },
        System.currentTimeMillis(),
    )

    private fun openOn(plan: SessionPath.Plan) = SessionChannel.openPlanned(
        plan = plan,
        configuredPins = listOf(SELF_SIGNED_PIN),
        typedPin = "",
        fromLookup = SELF_SIGNED_PIN,
        pairingCode = null,
        allowPlaintext = false,
    )

    @Test
    fun `中继腿让位时直连只写 TLS 握手记录，立刻重连也一样`() {
        TlsTestServer("selfsigned.pem", "selfsigned.key").use { host ->
            ForwardingHost(host.port).use { direct ->
                // 中继那头是一个**会计数**的可达对端：直连腿先成时它应该一次都没被拨过。
                // 为什么不能用 `relayTriedLine` 判：`directFirst` 每条腿各用一个 SessionClient，
                // 返回的只有赢家，直连那个实例的该字段恒为 null —— 那样断言永远绿（假通过）。
                ForwardingHost(host.port, prelude = true).use { relay ->
                    // 两次连着建：第二次紧接着第一次的关闭，正是真机上"第二次连接"的时序。
                    repeat(2) { index ->
                        val plan = planFor(direct.port, relay.port)
                        assertTrue(
                            "这条必须判成「可直连、有中继后备」：$plan",
                            plan is SessionPath.Plan.DirectFirst,
                        )
                        val opened = openOn(plan)
                        try {
                            assertEquals("第 ${index + 1} 次没有走直连", SessionRouteKind.DIRECT, opened.route)
                            assertEquals("TLSv1.3", opened.client.negotiatedProtocol)
                        } finally {
                            opened.client.close()
                        }
                        val first = direct.firstChunks[index]
                        // 0x16 = TLS handshake record；中继前导的第一个字节是 'N'(0x4E)。
                        assertEquals(
                            "第 ${index + 1} 次直连的首字节不是 TLS 握手记录（收到 0x%02X）"
                                .format(first[0].toInt() and 0xff),
                            0x16,
                            first[0].toInt() and 0xff,
                        )
                        assertFalse(
                            "中继前导被写进了直连 socket：${String(first, Charsets.US_ASCII)}",
                            String(first, Charsets.US_ASCII).contains(RelayPrelude.MAGIC),
                        )
                    }
                    assertEquals("两次会话两次拨号", 2, direct.accepted.get())
                    assertEquals("中继一次都不该被拨（直连已经先成）", 0, relay.accepted.get())
                }
            }
        }
    }

    @Test
    fun `对端不说话：归成连接类失败，握持预算来自 socket 超时`() {
        SilentHost().use { silent ->
            val plan = planFor(silent.port, null)
            assertTrue("没有中继授权时也应当是直连优先：$plan", plan is SessionPath.Plan.DirectFirst)
            val began = System.nanoTime()
            val failure: Exception = try {
                openOn(plan)
                throw AssertionError("对端不说话时这条会话不许被当成成功")
            } catch (e: Exception) {
                e
            }
            val budgetMs = (System.nanoTime() - began) / 1_000_000
            println("    直连握持预算实测 = ${budgetMs}ms（对端 accept 之后一个字节都不回）")
            assertTrue("失败原因应当是连接类（回落/重连才接手）：$failure", SessionPath.isConnectivityFailure(failure))
            assertTrue("握持预算没有上界（${budgetMs}ms）：这条腿会把用户永远挂住", budgetMs in 1..15_000)
            assertEquals("对端确实被拨过一次", 1, silent.accepted.get())
        }
    }
}

/** 假宿主：只 accept、不读不写 —— 复现"宿主卡在别处、直连在门口等"的那一段。 */
private class SilentHost : Closeable {

    private val server = ServerSocket(0, 4, InetAddress.getByName("127.0.0.1"))
    private val held = CopyOnWriteArrayList<Socket>()
    val accepted = AtomicInteger()
    val port: Int get() = server.localPort

    private val loop = Thread({
        while (true) {
            val client = try {
                server.accept()
            } catch (_: Exception) {
                return@Thread
            }
            accepted.incrementAndGet()
            held.add(client)
        }
    }, "silent-host").apply { isDaemon = true; start() }

    override fun close() {
        runCatching { server.close() }
        loop.join(1_000)
        held.forEach { runCatching { it.close() } }
    }
}
