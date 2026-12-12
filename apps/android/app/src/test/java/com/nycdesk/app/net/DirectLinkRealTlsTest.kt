package com.nycdesk.app.net

import org.junit.Assert.*
import org.junit.Test

/**
 * 直连身份的**真 TLS** 验收（NYCD-163 任务书「集成层」）。
 *
 * 为什么不能用假 TrustManager 直接调一遍判定：要证明的是「一次真实握手拿到的指纹」与
 * 「第二次连接钉住它」、「换了一张证书会被拒」这三件事连起来成立。假的调用能证明判定函数，
 * 证明不了 JSSE 是否把我们记下的 pin 真的钉在了会话上（NYCD-124 的教训：同源证据不算证据）。
 *
 * 服务端是 `[TlsTestServer]`（127.0.0.1 + 系统分配端口 + 自签夹具 `selfsigned.pem`）。
 * 期望 pin 来自**另一条路径**：`openssl x509 -pubkey | pkey -pubin -outform DER | dgst -sha256`
 * = `83856cb4…`，不是 `TlsPin.spkiPin` 自己算自己。
 *
 * 会话这一跳用真的 [SessionClient]：`connect()` 只做 TLS 握手（不跑 SRP），
 * 于是「第二次连接钉住了这张证书」由 `verifiedPin` 直接读出，而不是靠工厂参数自证。
 */
class DirectLinkRealTlsTest {

    private val expectedPin = "83856cb47aa93d3a9442d4ec9478f3f437c1a45c62cd106b0d42ea88377de4c6"

    /** 生产形状的工厂：探测走真 TLS，会话走 [SessionClient]（TLS 1.3 + pin）。 */
    private class RealFactory : DirectLink.ConnectionFactory {
        var signalingCalls = 0
        var sessions = 0
        val clients = mutableListOf<SessionClient>()

        override fun signaling(host: String, port: Int, trust: SignalingTrust): SignalingClient {
            signalingCalls++
            throw AssertionError("直连不该建信令连接：$host:$port")
        }

        override fun presentedPin(target: DirectAddress.Target): String =
            DirectProbe.identity(target.host, target.port, connectTimeoutMs = 2_000)

        override fun session(
            target: DirectAddress.Target,
            pinHex: String,
            pairingCode: String,
        ): SessionChannel.Opened {
            sessions++
            val client = SessionClient(
                target.host,
                target.port,
                timeoutMs = 2_000,
                pinHex = pinHex,
                pairingCode = pairingCode,
            )
            client.connect()
            clients += client
            return SessionChannel.Opened(
                client = client,
                label = "TLS · pin 已校验 · 直连（不经服务器）",
                route = SessionRouteKind.DIRECT,
                badge = null,
                srp = null,
            )
        }
    }

    private fun withServer(block: (DirectAddress.Target) -> Unit) {
        TlsTestServer("selfsigned.pem", "selfsigned.key").use { server ->
            block(DirectAddress.Target("127.0.0.1", server.port))
        }
    }

    @Test
    fun `探测拿到的是叶子 SPKI，与 openssl 独立算出的一致`() {
        withServer { target ->
            assertEquals(expectedPin, DirectProbe.identity(target.host, target.port, connectTimeoutMs = 2_000))
        }
    }

    /**
     * 现场：宿主刚重启，`port=7812` 已经在 listen，但 accept 循环要 3 s 后才回来（COL-264 追查里
     * 实测宿主启动期这段空白是 6.05 s）。TCP 进内核 backlog、TLS 无人应答。
     *
     * 这条断言的是「拨号预算 2 s、等 TLS 读预算 ≥ 3 s」，不是某个具体常量：
     * 拿生产接线（拨号 2 s）来量，时钟要真的走过 2.5 s 以上才算等到晚到的 accept。
     */
    @Test
    fun `宿主 3 秒后才 accept，探针不许判成超时`() {
        TlsTestServer("selfsigned.pem", "selfsigned.key", acceptDelayMs = 3_000).use { server ->
            val began = System.currentTimeMillis()
            val pin = DirectProbe.identity("127.0.0.1", server.port, connectTimeoutMs = CandidateRouting.LAN_DIAL_TIMEOUT_MS)
            val took = System.currentTimeMillis() - began
            assertEquals(expectedPin, pin)
            assertTrue("必须真的等到了晚到的 accept：${took}ms", took >= 2_500)
        }
    }

    @Test
    fun `首连确认后落盘，二次直达不再问、且会话钉住这张证书`() {
        withServer { target ->
            val storage = MemoryPinStorage()
            val store = DirectPinStore(storage)
            val factory = RealFactory()
            var confirmations = 0
            try {
                val first = DirectLink.open(target, "ABCD-2345", store, factory) { verdict, _ ->
                    confirmations++
                    assertEquals(expectedPin, verdict.presented)
                    true
                }
                assertTrue(first is DirectLink.Outcome.Connected)
                assertEquals(expectedPin, store.pinFor(target.key))
                assertEquals(expectedPin, (first as DirectLink.Outcome.Connected).opened.client.verifiedPin)

                val second = DirectLink.open(target, "ABCD-2345", store, factory) { _, _ ->
                    throw AssertionError("记录一致时不许再问")
                }
                val connected = second as DirectLink.Outcome.Connected
                assertEquals("第二次不再确认", 1, confirmations)
                assertEquals(expectedPin, connected.opened.client.verifiedPin)
                assertEquals(2, factory.sessions)
                assertEquals("整条直连没有碰信令", 0, factory.signalingCalls)
            } finally {
                factory.clients.forEach { runCatching { it.close() } }
            }
        }
    }

    @Test
    fun `这台机器的证书换了就拒绝，一次会话都不建`() {
        withServer { target ->
            // 记录里留着**另一台机器**的指纹 = 这个地址背后的机器换了证书。
            val store = DirectPinStore(MemoryPinStorage())
            store.remember(target.key, "c".repeat(64))
            val factory = RealFactory()
            val outcome = DirectLink.open(target, "ABCD-2345", store, factory) { _, _ ->
                throw AssertionError("pin 变化不许走确认流程")
            }
            assertPinChangeRefused(outcome, store, target, "c".repeat(64), factory.sessions, factory.signalingCalls)
        }
    }
}
