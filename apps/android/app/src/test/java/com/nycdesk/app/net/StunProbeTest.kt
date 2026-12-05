package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.IOException

/**
 * 映射探测（[StunProbe]）的判据（NYCD-158）。
 *
 * 这里用假传输而不是真 socket：本机没有 NAT，"真 NAT 会不会给同一个映射"是测不出来的，
 * 但**判据本身**（txid 必须对上、OTHER-ADDRESS 优先、端口相同才判锥型、重传、失败要说是哪一步）
 * 是能逐条钉死的，而且每条都能被人为改坏。
 *
 * 回包字节在测试里**独立编出来**（[successResponse]）：生产侧只有解析器
 * （`Stun.parseBindingResponse`），如果这里复用生产的编码路径，解析器的偏移量写错也照样绿。
 */
class StunProbeTest {

    private class FakeClock(var now: Long = 0L) {
        operator fun invoke(): Long = now
    }

    private class FakeTransport(private val clock: FakeClock) : StunTransport {
        class Sent(val host: String, val port: Int, val bytes: ByteArray)

        private class Pending(val atMs: Long, val payload: ByteArray, val host: String, val port: Int)

        val sent = mutableListOf<Sent>()
        var sendFailure: IOException? = null
        private val pending = mutableListOf<Pending>()

        /** 让下一次 [receive] 在 [delayMs] 后拿到 [payload]。 */
        fun replyAfter(delayMs: Long, payload: ByteArray, host: String = "198.51.100.1", port: Int = 3478) {
            pending += Pending(clock.now + delayMs, payload, host, port)
        }

        override fun send(datagram: ByteArray, host: String, port: Int) {
            sendFailure?.let { throw it }
            sent += Sent(host, port, datagram)
        }

        override fun receive(timeoutMs: Int): StunTransport.Datagram? {
            val next = pending.minByOrNull { it.atMs }
            if (next == null || next.atMs > clock.now + timeoutMs) {
                clock.now += timeoutMs
                return null
            }
            clock.now = next.atMs
            pending.remove(next)
            return StunTransport.Datagram(next.payload, next.payload.size, next.host, next.port)
        }
    }

    /** 一条 Binding Success（独立编码）：XOR-MAPPED-ADDRESS 必有，OTHER-ADDRESS 可选。 */
    private fun successResponse(
        txid: ByteArray,
        mappedHost: String = "203.0.113.5",
        mappedPort: Int = 50000,
        other: String? = null,
    ): ByteArray {
        val attrs = mutableListOf<ByteArray>()
        attrs += xorAddress(Stun.ATTR_XOR_MAPPED_ADDRESS, mappedHost, mappedPort)
        if (other != null) {
            val host = other.substringBefore(':')
            attrs += xorAddress(Stun.ATTR_OTHER_ADDRESS, host, other.substringAfter(':').toInt())
        }
        val body = attrs.fold(ByteArray(0)) { acc, it -> acc + it }
        val out = ByteArray(Stun.HEADER_BYTES) { 0 }
        out[0] = 0x01
        out[1] = 0x01
        out[2] = ((body.size ushr 8) and 0xFF).toByte()
        out[3] = (body.size and 0xFF).toByte()
        out[4] = 0x21
        out[5] = 0x12
        out[6] = 0xA4.toByte()
        out[7] = 0x42
        System.arraycopy(txid, 0, out, 8, Stun.TXID_BYTES)
        return out + body
    }

    private fun xorAddress(type: Int, host: String, port: Int): ByteArray {
        val octets = host.split('.').map { it.toInt() }
        val out = ByteArray(12)
        out[0] = ((type ushr 8) and 0xFF).toByte()
        out[1] = (type and 0xFF).toByte()
        out[2] = 0
        out[3] = 8
        out[4] = 0
        out[5] = 0x01
        out[6] = (((port ushr 8) and 0xFF) xor 0x21).toByte()
        out[7] = ((port and 0xFF) xor 0x12).toByte()
        out[8] = (octets[0] xor 0x21).toByte()
        out[9] = (octets[1] xor 0x12).toByte()
        out[10] = (octets[2] xor 0xA4).toByte()
        out[11] = (octets[3] xor 0x42).toByte()
        return out
    }

    private fun txidOf(request: ByteArray): ByteArray = request.copyOfRange(8, 8 + Stun.TXID_BYTES)

    private fun probe(
        transport: StunTransport,
        clock: FakeClock,
        host: String = "test.stun.invalid",
        port: Int = 3478,
        attempts: Int = StunProbe.DEFAULT_ATTEMPTS,
        secondTarget: String? = null,
    ) = StunProbe.probe(
        transport = transport,
        serverHost = host,
        serverPort = port,
        secondTarget = secondTarget,
        attempts = attempts,
        nowMs = { clock.now },
        txid = { ByteArray(Stun.TXID_BYTES) { index -> (index + 1).toByte() } },
    )

    /**
     * 两次探测看到同一个 ip:port = 映射与目标无关（锥型）。
     *
     * 怎么让它红过：把 [StunProbe] 里那个相等的判据改成 `!=`，本用例报
     * `expected EndpointIndependent but was AddressPortDependent`。
     */
    @Test
    fun endpointIndependentWhenBothProbesAgree() {
        val clock = FakeClock()
        val transport = FakeTransport(clock)
        val id = ByteArray(12) { index -> (index + 1).toByte() }
        transport.replyAfter(20, successResponse(id))
        transport.replyAfter(40, successResponse(id, mappedPort = 50000))
        val result = probe(transport, clock)
        assertTrue(result.detail, result.ok)
        assertEquals("203.0.113.5", result.mapped?.host)
        assertEquals(50000, result.mapped?.port)
        assertEquals(NatMapping.EndpointIndependent, result.mapping)
        assertEquals("第二个目标没试：${result.secondTarget}", "test.stun.invalid:3479", result.secondTarget)
        // 20ms 是脚本里给的延迟：RTT 必须是量出来的，不是常数。
        assertEquals(20L, result.rttMs)
    }

    /**
     * 两个目标看到的公网端口不同 = 端口相关型（对称型），打不了洞。
     *
     * 怎么让它红过：把判据改成永远 `EndpointIndependent`，本用例报
     * `expected AddressPortDependent but was EndpointIndependent`。
     */
    @Test
    fun addressPortDependentWhenPortsDiffer() {
        val clock = FakeClock()
        val transport = FakeTransport(clock)
        val id = ByteArray(12) { index -> (index + 1).toByte() }
        transport.replyAfter(10, successResponse(id, mappedPort = 50000))
        transport.replyAfter(10, successResponse(id, mappedPort = 50001))
        val result = probe(transport, clock)
        assertEquals(NatMapping.AddressPortDependent, result.mapping)
        assertTrue(result.detail, result.detail.contains("mapping=AddressPortDependent"))
    }

    /**
     * 服务端给了 OTHER-ADDRESS 就打到那儿去，别自己猜端口 +1。
     *
     * 怎么让它红过：把 `firstResult.other` 那一支删掉（永远用 port+1），
     * `sent[1].port` 变成 3479、`secondTarget` 变成 `test.stun.invalid:3479`，本用例两条断言都红。
     */
    @Test
    fun otherAddressWinsOverPortPlusOne() {
        val clock = FakeClock()
        val transport = FakeTransport(clock)
        val id = ByteArray(12) { index -> (index + 1).toByte() }
        transport.replyAfter(10, successResponse(id, other = "203.0.113.9:4000"))
        transport.replyAfter(10, successResponse(id))
        val result = probe(transport, clock)
        assertEquals("203.0.113.9:4000", result.secondTarget)
        assertEquals(2, transport.sent.size)
        assertEquals("203.0.113.9", transport.sent[1].host)
        assertEquals(4000, transport.sent[1].port)
    }

    /**
     * 没有 OTHER-ADDRESS 时退到"同 IP 的 port+1"（本仓库服务端的第二条腿）。
     *
     * 怎么让它红过：把退回目标的端口写成 `serverPort`（不 +1），`sent[1].port` 变成 3478，本用例红。
     */
    @Test
    fun fallsBackToServerPortPlusOne() {
        val clock = FakeClock()
        val transport = FakeTransport(clock)
        val id = ByteArray(12) { index -> (index + 1).toByte() }
        transport.replyAfter(10, successResponse(id))
        transport.replyAfter(10, successResponse(id))
        probe(transport, clock)
        assertEquals(2, transport.sent.size)
        assertEquals("test.stun.invalid", transport.sent[1].host)
        assertEquals(3479, transport.sent[1].port)
    }

    /**
     * 事务 ID 对不上的回包必须丢掉。
     *
     * 为什么这条最重要：打洞阶段会同时问多个目标，一条迟到的回包被当成别的目标的答案，
     * 就会把映射行为判反 —— 锥型判成对称型会白白放弃一条能走的直连。
     *
     * 怎么让它红过：把 [Stun.parseBindingResponse] 的 `expectedTxid` 传 null，本用例报
     * `expected 203.0.113.5 but was 198.18.0.1`（冒名那条被当成了答案）。
     */
    @Test
    fun foreignTransactionIdIsIgnored() {
        val clock = FakeClock()
        val transport = FakeTransport(clock)
        val id = ByteArray(12) { index -> (index + 1).toByte() }
        val impostor = ByteArray(12) { 0x7F }
        // 先来一条冒名的（txid 不对、映射地址也不对），再来一条真的。
        transport.replyAfter(5, successResponse(impostor, mappedHost = "198.18.0.1", mappedPort = 1234))
        transport.replyAfter(15, successResponse(id))
        val result = probe(transport, clock)
        assertEquals("203.0.113.5", result.mapped?.host)
        assertEquals(50000, result.mapped?.port)
        assertEquals(15L, result.rttMs)
    }

    /**
     * 第一次没回包时要重传，而不是立刻判"不支持打洞"。
     *
     * 怎么让它红过：`attempts = 1` 跑本用例（把 [probe] 的 attempts 传 1），
     * `ok` 变成 false，`sent.size` 停在 1。
     */
    @Test
    fun retriesOnceWhenFirstAttemptTimesOut() {
        val clock = FakeClock()
        val transport = FakeTransport(clock)
        val id = ByteArray(12) { index -> (index + 1).toByte() }
        // 600ms 才回：超过第一次 500ms 的等待窗口，只有重传之后才收得到。
        transport.replyAfter(600, successResponse(id))
        val result = probe(transport, clock)
        assertTrue(result.detail, result.ok)
        assertTrue("必须至少发了两条请求：${transport.sent.size}", transport.sent.size >= 2)
        val different = transport.sent[0].bytes.copyOfRange(8, 20) != transport.sent[1].bytes.copyOfRange(8, 20)
        assertTrue("每次重传必须是新事务 ID（否则迟到的回包会答错题）", different)
        assertEquals("203.0.113.5", result.mapped?.host)
    }

    /**
     * 没配置 STUN 时不许发任何包，也不许把原因说成网络故障。
     *
     * 怎么让它红过：把 `serverHost.isBlank()` 那一支删掉，`transport.sent` 会变成 2（真去发包了）。
     */
    @Test
    fun missingConfigurationIsItsOwnReason() {
        val clock = FakeClock()
        val transport = FakeTransport(clock)
        val result = probe(transport, clock, host = "")
        assertTrue(transport.sent.isEmpty())
        assertTrue(result.detail, result.detail.contains("未配置 STUN 服务器地址"))
        assertEquals(NatMapping.Unknown, result.mapping)
    }

    /**
     * 完全没回包时的原因必须带目标地址与次数，不能被概括成"连接超时"。
     *
     * 怎么让它红过：把 `detail` 换成固定串"STUN 超时"，本用例三条断言都红。
     */
    @Test
    fun noReplyNamesTheTargetAndAttempts() {
        val clock = FakeClock()
        val transport = FakeTransport(clock)
        val result = probe(transport, clock)
        assertTrue(!result.ok)
        assertTrue(result.detail, result.detail.contains("test.stun.invalid:3478"))
        assertTrue(result.detail, result.detail.contains("2/2 次"))
        assertEquals(2, transport.sent.size)
    }

    /**
     * 发不出去（权限/网卡/地址解析）要立刻报出来，不要空等满 2 × 500ms 再报超时。
     *
     * 怎么让它红过：把 `catch (e: IOException)` 那一支删掉，本用例会抛异常（而不是给出原因）。
     */
    @Test
    fun sendFailureIsReportedWithCause() {
        val clock = FakeClock()
        val transport = FakeTransport(clock)
        transport.sendFailure = IOException("Network is unreachable")
        val result = probe(transport, clock)
        assertTrue(!result.ok)
        assertTrue(result.detail, result.detail.contains("发不出去"))
        assertTrue(result.detail, result.detail.contains("Network is unreachable"))
        assertEquals(0L, clock.now)
    }

    /**
     * 映射拿到了、但第二目标没回包：映射要留下（还能试打），映射行为报 Unknown（不许猜成锥型）。
     *
     * 怎么让它红过：把 `!again.ok` 那支删掉，`result.mapped` 会断在第二条（null）；或者把 mapping
     * 直接写成 EndpointIndependent，第三条断言红。
     */
    @Test
    fun missingSecondTargetKeepsMappingButNotBehavior() {
        val clock = FakeClock()
        val transport = FakeTransport(clock)
        val id = ByteArray(12) { index -> (index + 1).toByte() }
        transport.replyAfter(10, successResponse(id))
        val result = probe(transport, clock)
        assertNotNull(result.mapped)
        assertTrue(result.ok)
        assertEquals(NatMapping.Unknown, result.mapping)
        assertTrue(result.detail, result.detail.contains("映射行为不明"))
    }

    /**
     * 外部指定的第二目标优先于 OTHER-ADDRESS 与 port+1：自建 STUN 只开一个端口时，
     * 换一个不同 IP 的第二目标是唯一还能测出映射行为的办法。
     *
     * 怎么让它红过：把 `secondTarget?.let { … }` 那一支删掉，第二个包会打到 `test.stun.invalid:3479`，
     * 本用例两条断言红。
     */
    @Test
    fun explicitSecondTargetWins() {
        val clock = FakeClock()
        val transport = FakeTransport(clock)
        val id = ByteArray(12) { index -> (index + 1).toByte() }
        transport.replyAfter(10, successResponse(id, other = "203.0.113.9:4000"))
        transport.replyAfter(10, successResponse(id))
        val result = probe(transport, clock, secondTarget = "198.51.100.77:19302")
        assertEquals("198.51.100.77:19302", result.secondTarget)
        assertEquals("198.51.100.77", transport.sent[1].host)
        assertEquals(19302, transport.sent[1].port)
    }

    /**
     * 第二目标格式不对：保留映射，但不许拿它去发包、也不许把原因藏起来。
     *
     * 怎么让它红过：把 `port !in 1..65535` 那一支删掉，`transport.sent.size` 会变成 2（真去发了）。
     */
    @Test
    fun malformedSecondTargetIsReported() {
        val clock = FakeClock()
        val transport = FakeTransport(clock)
        val id = ByteArray(12) { index -> (index + 1).toByte() }
        transport.replyAfter(10, successResponse(id))
        val result = probe(transport, clock, secondTarget = "no-port-here")
        assertEquals(1, transport.sent.size)
        assertEquals(NatMapping.Unknown, result.mapping)
        assertTrue(result.detail, result.detail.contains("不是 host:port"))
    }
}
