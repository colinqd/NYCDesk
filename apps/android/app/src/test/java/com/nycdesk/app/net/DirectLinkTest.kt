package com.nycdesk.app.net

import org.junit.Assert.*
import org.junit.Test

/**
 * 直连建链的顺序与「不碰信令」的结构保证（NYCD-163 任务书第 1 条）。
 *
 * 关键断言不是「日志里没有信令地址」，而是**注入的工厂没被调用**：`signaling` 一被碰就
 * 抛 AssertionError，直连的三条路径（首连、二次、pin 变了）都必须走到终点而不触发它。
 *
 * 造红：在 [DirectLink.open] 开头加一句 `factory.signaling(...)`，四条用例同时红
 * （其中三条报 "直连不该建信令连接"，另一条在构造桩时就红）。
 */
class DirectLinkTest {

    private val pinA = "a".repeat(64)
    private val pinB = "b".repeat(64)
    private val target = DirectAddress.parse("192.168.1.10:7812")

    private class FakeFactory(
        private val pin: String,
        private val probeError: Exception? = null,
        private val sessionError: Exception? = null,
        /** 前 N 次探测抛 [probeError]（没给就用读超时），之后正常返回 pin。 */
        private val probeFailures: Int = 0,
        /** 前 N 次建会话抛 [sessionError]（没给就用读超时），之后正常建起来。 */
        private val sessionFailures: Int = 0,
    ) : DirectLink.ConnectionFactory {
        var signalingCalls = 0
        var probeCalls = 0
        var sessionCalls = 0
        var lastPinned: String? = null

        override fun signaling(host: String, port: Int, trust: SignalingTrust): SignalingClient {
            signalingCalls++
            throw AssertionError("直连不该建信令连接：$host:$port")
        }

        override fun presentedPin(target: DirectAddress.Target): String {
            probeCalls++
            if (probeCalls <= probeFailures) {
                throw probeError ?: java.net.SocketTimeoutException("Read timed out")
            }
            probeError?.let { throw it }
            return pin
        }

        override fun session(
            target: DirectAddress.Target,
            pinHex: String,
            pairingCode: String,
        ): SessionChannel.Opened {
            sessionCalls++
            lastPinned = pinHex
            if (sessionCalls <= sessionFailures) {
                throw sessionError ?: java.net.SocketTimeoutException("Read timed out")
            }
            sessionError?.let { throw it }
            return SessionChannel.Opened(
                client = SessionClient("127.0.0.1", 1),
                label = "TLS · pin 已校验",
                route = SessionRouteKind.DIRECT,
                badge = null,
                srp = SessionClient.SrpResult.Ok,
            )
        }
    }

    private fun storeWith(vararg records: Pair<String, String>): DirectPinStore {
        val store = DirectPinStore(MemoryPinStorage())
        records.forEach { (addr, pin) -> store.remember(addr, pin) }
        return store
    }

    @Test
    fun `首次连接必须确认，确认后记住 pin 并用它建会话`() {
        val store = DirectPinStore(MemoryPinStorage())
        val factory = FakeFactory(pinA)
        var asked: DirectPin.Verdict.FirstUse? = null
        val outcome = DirectLink.open(target, "ABCD-2345", store, factory) { verdict, addr ->
            asked = verdict
            assertEquals(target, addr)
            true
        }
        assertTrue(outcome is DirectLink.Outcome.Connected)
        assertEquals("必须让用户看过指纹", pinA, (asked as DirectPin.Verdict.FirstUse).presented)
        assertEquals(1, factory.sessionCalls)
        assertEquals("会话必须钉住刚确认的那张证书", pinA, factory.lastPinned)
        assertEquals("确认之后才落盘", pinA, store.pinFor(target.key))
        assertEquals("直连不许碰信令", 0, factory.signalingCalls)
    }

    @Test
    fun `首次连接被拒绝就不建会话、也不留记录`() {
        val store = DirectPinStore(MemoryPinStorage())
        val factory = FakeFactory(pinA)
        val outcome = DirectLink.open(target, "ABCD-2345", store, factory) { _, _ -> false }
        assertTrue(outcome is DirectLink.Outcome.Refused)
        assertTrue((outcome as DirectLink.Outcome.Refused).message.contains("已取消"))
        assertEquals(0, factory.sessionCalls)
        assertNull("没有确认就没有记录", store.pinFor(target.key))
        assertEquals(0, factory.signalingCalls)
    }

    @Test
    fun `二次连接不再确认，直接拿记录里的 pin 建会话`() {
        val store = storeWith(target.key to pinA)
        val factory = FakeFactory(pinA)
        val outcome = DirectLink.open(target, "ABCD-2345", store, factory) { _, _ ->
            throw AssertionError("已有记录时不许再弹首次确认")
        }
        val connected = outcome as DirectLink.Outcome.Connected
        assertFalse(connected.firstUse)
        assertEquals(pinA, factory.lastPinned)
        assertEquals(0, factory.signalingCalls)
    }

    @Test
    fun `pin 变了就拒绝，不建会话、不弹确认、不留新记录`() {
        val store = storeWith(target.key to pinA)
        val factory = FakeFactory(pinB)
        val outcome = DirectLink.open(target, "ABCD-2345", store, factory) { _, _ ->
            throw AssertionError("pin 变化不许走确认流程")
        }
        assertPinChangeRefused(outcome, store, target, pinA, factory.sessionCalls, factory.signalingCalls)
        assertEquals("身份变了是事实，不许重试", 1, factory.probeCalls)
    }

    @Test
    fun `界面那行按核实身份到建立会话推进`() {
        val stages = mutableListOf<DirectLink.Stage>()
        val store = storeWith(target.key to pinA)
        DirectLink.open(target, "ABCD-2345", store, FakeFactory(pinA), onStage = { stages += it }) { _, _ -> true }
        assertEquals(listOf(DirectLink.Stage.IDENTITY, DirectLink.Stage.SESSION), stages)
    }

    /**
     * 现场形状：宿主刚重启，7812 已经在 listen 但还没回到 accept 循环 —— 客户端的 TCP 连得上，
     * 等 TLS 的那一跳要几秒。以前探针的读预算和拨号预算共用 2 s，于是这种情况一律判成失败，
     * 用户看到的就是「每次第一次都连不上，第二次才好」。
     */
    @Test
    fun `探针读超时重试一次，第二次就成`() {
        val store = storeWith(target.key to pinA)
        val factory = FakeFactory(pinA, probeFailures = 1)
        val outcome = DirectLink.open(target, "ABCD-2345", store, factory) { _, _ -> true }
        assertTrue("$outcome", outcome is DirectLink.Outcome.Connected)
        assertEquals("超时重试一次：两次探测", 2, factory.probeCalls)
        assertEquals("重试不许把身份错误洗成成功", 0, factory.signalingCalls)
    }

    @Test
    fun `会话通道读超时重试一次，第二次就成`() {
        val store = storeWith(target.key to pinA)
        val factory = FakeFactory(pinA, sessionFailures = 1)
        val outcome = DirectLink.open(target, "ABCD-2345", store, factory) { _, _ -> true }
        assertTrue("$outcome", outcome is DirectLink.Outcome.Connected)
        assertEquals("超时重试一次：两次建会话", 2, factory.sessionCalls)
    }

    /** 白名单的另一半：重试次数有上限，第三次失败必须原样报出去，不能无限转。 */
    @Test
    fun `超时也只重试一次，第二次还超时就把失败原样报出去`() {
        val factory = FakeFactory(pinA, probeFailures = 9)
        val outcome = DirectLink.open(target, "ABCD-2345", storeWith(target.key to pinA), factory) { _, _ -> true }
        val refused = outcome as DirectLink.Outcome.Refused
        assertTrue(refused.message, refused.message.contains(target.addr))
        assertEquals("总共两次尝试，不许更多", 2, factory.probeCalls)
    }

    /** 身份类的失败一次都不许重试：重试会把「证书被换了」洗成「超时」。 */
    @Test
    fun `证书不匹配与配对码错绝不重试`() {
        val pinned = storeWith(target.key to pinA)
        val mismatchFactory = FakeFactory(
            pinA,
            sessionError = TlsPinMismatchException(listOf(pinA), pinB),
            sessionFailures = 9,
        )
        val mismatch = DirectLink.open(target, "ABCD-2345", pinned, mismatchFactory) { _, _ -> true }
        assertTrue("$mismatch", mismatch is DirectLink.Outcome.Refused)
        assertEquals("证书不匹配只试一次", 1, mismatchFactory.sessionCalls)

        val authFactory = FakeFactory(
            pinA,
            sessionError = java.io.IOException("SRP 握手失败：AUTH_FAILED"),
            sessionFailures = 9,
        )
        val auth = DirectLink.open(target, "ABCD-2345", pinned, authFactory) { _, _ -> true }
        assertTrue("$auth", auth is DirectLink.Outcome.Refused)
        assertEquals("配对码错只试一次", 1, authFactory.sessionCalls)

        // 认不出来的证书类错误也必须走同一条否定：不许因为消息里没有关键字就被重试一次。
        val certFactory = FakeFactory(
            pinA,
            sessionError = java.security.cert.CertificateException("TLS_CERT_EXPIRED"),
            sessionFailures = 9,
        )
        val cert = DirectLink.open(target, "ABCD-2345", pinned, certFactory) { _, _ -> true }
        assertTrue("$cert", cert is DirectLink.Outcome.Refused)
        assertEquals("未知证书错误只试一次", 1, certFactory.sessionCalls)
    }

    @Test
    fun `五种失败各有一句人能看懂的话`() {
        val cases = listOf(
            Triple("refused", java.net.ConnectException("Connection refused"), "没有在监听"),
            Triple("timeout", java.net.SocketTimeoutException("connect timed out"), "没有应答"),
            Triple("unreachable", java.net.NoRouteToHostException("No route to host"), "不可达"),
            Triple("unknown host", java.net.UnknownHostException("Unable to resolve host \"pc\""), "解析不出来"),
            Triple("not a host", java.io.IOException("SSLHandshakeException: handshake failed"), "TLS"),
        )
        for ((name, error, expected) in cases) {
            val outcome = DirectLink.open(target, "ABCD-2345", DirectPinStore(MemoryPinStorage()), FakeFactory(pinA, probeError = error)) { _, _ -> true }
            val refused = outcome as DirectLink.Outcome.Refused
            assertTrue("$name → ${refused.message}", refused.message.contains(expected))
            assertTrue("$name 要指出是哪台：${refused.message}", refused.message.contains(target.addr))
            assertTrue("$name 的详情要留技术原文：${refused.detail}", refused.detail.contains(target.addr) || refused.detail.isNotEmpty())
        }
    }

    @Test
    fun `会话这一跳的失败也分类：证书被换掉与配对码错`() {
        val pinned = storeWith(target.key to pinA)
        val mismatch = DirectLink.open(
            target, "ABCD-2345", pinned,
            FakeFactory(pinA, sessionError = TlsPinMismatchException(listOf(pinA), pinB)),
        ) { _, _ -> true } as DirectLink.Outcome.Refused
        assertTrue(mismatch.message, mismatch.message.contains("不是同一张"))
        assertFalse(mismatch.message, mismatch.message.contains("配对码"))

        val wrongCode = DirectLink.open(
            target, "ABCD-2345", pinned,
            FakeFactory(pinA, sessionError = java.io.IOException("SRP 握手失败：AUTH_FAILED")),
        ) { _, _ -> true } as DirectLink.Outcome.Refused
        assertTrue(wrongCode.message, wrongCode.message.contains("配对码不对"))

        // 对面根本不是被控端（握手期通道就没了）：说成「码错」会让人去抄码，而问题在端口。
        val notAHost = DirectLink.open(
            target, "ABCD-2345", pinned,
            FakeFactory(pinA, sessionError = java.io.IOException("SRP 握手失败：握手期间通道被对端关闭")),
        ) { _, _ -> true } as DirectLink.Outcome.Refused
        assertTrue(notAHost.message, notAHost.message.contains("端口"))
        assertFalse(notAHost.message, notAHost.message.contains("配对码不对"))
    }

    @Test
    fun `会话通道被对端关掉说关链，不说成认证失败`() {
        val pinned = storeWith(target.key to pinA)
        val closed = DirectLink.open(
            target, "ABCD-2345", pinned,
            FakeFactory(
                pinA,
                sessionError = java.io.IOException(
                    "SSLHandshakeException: connection closed",
                    java.io.EOFException("connection closed"),
                ),
            ),
        ) { _, _ -> true } as DirectLink.Outcome.Refused
        assertTrue(closed.message, closed.message.contains("关闭了连接"))
        assertTrue(closed.message, closed.message.contains(target.addr))
        // 这句以前落在「TLS 没握上手 → 对端可能不是被控端」，把用户引去改端口。
        assertFalse(closed.message, closed.message.contains("认证失败"))
        assertFalse(closed.message, closed.message.contains("配对码不对"))
        assertFalse(closed.message, closed.message.contains("不是被控端"))
    }

    @Test
    fun `连接拒绝与超时标成可重试，身份类失败不可重试`() {
        val store = storeWith(target.key to pinA)
        val refused = DirectLink.open(
            target, "ABCD-2345", store,
            FakeFactory(pinA, probeError = java.net.ConnectException("Connection refused")),
        ) { _, _ -> true } as DirectLink.Outcome.Refused
        assertTrue("连接拒绝是瞬时网络失败，自动重连要能继续烧预算", refused.retriable)

        val mismatch = DirectLink.open(
            target, "ABCD-2345", store,
            FakeFactory(pinA, sessionError = TlsPinMismatchException(listOf(pinA), pinB)),
        ) { _, _ -> true } as DirectLink.Outcome.Refused
        assertFalse("身份类失败不许重试", mismatch.retriable)

        val cancelled = DirectLink.open(
            target, "ABCD-2345", DirectPinStore(MemoryPinStorage()), FakeFactory(pinA),
        ) { _, _ -> false } as DirectLink.Outcome.Refused
        assertFalse("用户取消不是瞬时网络失败", cancelled.retriable)
    }

    @Test
    fun `身份变了给出新旧指纹对照`() {
        val pinned = storeWith(target.key to pinA)
        val changed = DirectLink.open(
            target, "ABCD-2345", pinned,
            FakeFactory(pinA, sessionError = TlsIdentityChangedException(target.addr, pinA, pinB)),
        ) { _, _ -> true } as DirectLink.Outcome.Refused
        assertTrue(changed.message, changed.message.contains("身份变了"))
        assertTrue("旧指纹要在文案里：${changed.message}", changed.message.contains(TofuStore.prefix(pinA)))
        assertTrue("新指纹要在文案里：${changed.message}", changed.message.contains(TofuStore.prefix(pinB)))
        assertFalse(changed.message, changed.message.contains("认证失败"))
        // 指路必须是**真实存在的那一处**（F4）：主控页那张「详情」卡早就删了，
        // 照着「在详情里清除」找的用户找不到任何清除入口。
        assertTrue("要指到设置页的清除入口：${changed.message}",
            changed.message.contains(DirectPinStore.CLEAR_ENTRY))
        assertFalse("「详情」卡已经不存在了：${changed.message}", changed.message.contains("详情"))
    }
}
