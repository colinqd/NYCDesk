package com.nycdesk.app.net

import com.nycdesk.app.protocol.Msg
import com.nycdesk.app.protocol.PunchEndpoint
import com.nycdesk.app.protocol.Reply
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 打洞端点交换（`punch_offer` 113 / `punch_reply` 114）的判据（NYCD-158）。
 *
 * 为什么这一层要单独测：打洞能不能开始，取决于"对端往哪个公网地址打"这一条**跨进程**的事实，
 * 而它天然是异步的（两端 offer 的时刻不对称）。三条分支（对端已 offer / 还没 offer / 声明不支持）
 * 任何一条判错，用户看到的就是"连不上"或者"白等两秒"，且没有别的证据能区分。
 */
class PunchExchangeTest {

    private companion object {
        fun local() = PunchEndpoint(
            observedAddr = "198.51.100.5",
            observedPort = 62000,
            localAddr = "192.168.1.20",
            localPort = 41111,
            supports = true,
            mapping = "EndpointIndependent",
            ticket = 0x0BADC0DE11223344L,
        )

        fun peer(supports: Boolean = true) = PunchEndpoint(
            observedAddr = "203.0.113.77",
            observedPort = 51000,
            localPort = 0,
            supports = supports,
            mapping = "EndpointIndependent",
            ticket = 0x0BADC0DE11223344L,
        )
    }

    private class FakeSignaling {
        val sent = mutableListOf<String>()
        val incoming = ArrayDeque<Reply?>()
        var nullFirst = 0

        fun exchange(clock: FakeClock, waitMs: Long = 200): PunchExchange.Result =
            PunchExchange(
                send = { line -> sent += line },
                receive = {
                    if (nullFirst > 0) {
                        nullFirst -= 1
                        clock.now += 20
                        null
                    } else {
                        incoming.removeFirstOrNull()
                    }
                },
                nowMs = { clock.now },
            ).exchange("sess-1", local(), waitMs)
    }

    /**
     * 服务器手上已经有对端 endpoint：一次 punch_reply 就能开始打洞（省掉等转推的一个来回）。
     *
     * 怎么让它红过：把 `Reply.PunchReply` 分支里的 `if (!reply.matched) continue` 删掉、
     * 或把返回的 via 写死成 "punch_offer"，本用例的 `via` 断言红。
     */
    @Test
    fun matchedReplyYieldsPeer() {
        val clock = FakeClock()
        val fake = FakeSignaling()
        fake.incoming.addLast(Reply.PunchReply("sess-1", matched = true, peer = peer()))
        val result = fake.exchange(clock)
        assertTrue(result is PunchExchange.Result.Peer)
        val peerResult = result as PunchExchange.Result.Peer
        assertEquals("punch_reply", peerResult.via)
        assertEquals("203.0.113.77", peerResult.endpoint.observedAddr)
        assertEquals(51000, peerResult.endpoint.observedPort)
        // 发出去的那条必须是 punch_offer(113)，且带上本端实测的映射。
        assertEquals(1, fake.sent.size)
        val parsed = Reply.parse(fake.sent.first()) as Reply.Punch
        assertEquals("sess-1", parsed.sessionId)
        assertEquals("198.51.100.5", parsed.endpoint!!.observedAddr)
        assertEquals(62000, parsed.endpoint!!.observedPort)
    }

    /**
     * 对端还没 offer：matched=false 要**继续等**，不能当成"没有对端"直接失败。
     *
     * 怎么让它红过：把 `if (!reply.matched) continue` 改成返回 Failure，
     * 本用例就从 Peer 变成 Failure（真机上表现为"对端慢半秒就永远连不上"）。
     */
    @Test
    fun unmatchedReplyKeepsWaitingForForwardedOffer() {
        val clock = FakeClock()
        val fake = FakeSignaling()
        fake.incoming.addLast(Reply.PunchReply("sess-1", matched = false, peer = null))
        fake.incoming.addLast(Reply.Punch("sess-1", peer()))
        val result = fake.exchange(clock)
        val peerResult = result as PunchExchange.Result.Peer
        assertEquals("punch_offer", peerResult.via)
    }

    /**
     * 对端声明 `supports=false` 是**结论**：立刻失败，不再等满两秒。
     *
     * 怎么让它红过：删掉 `!peer.supports` 那一支，本用例会等到超时并报"对端没报端点"
     * （错误的原因：它明明报了，只是不支持）。
     */
    @Test
    fun unsupportedPeerFailsImmediatelyWithItsOwnReason() {
        val clock = FakeClock()
        val fake = FakeSignaling()
        fake.incoming.addLast(Reply.PunchReply("sess-1", matched = true, peer = peer(supports = false)))
        val result = fake.exchange(clock, waitMs = 2000)
        val failure = result as PunchExchange.Result.Failure
        assertTrue(failure.reason, failure.reason.contains("不支持 UDP 打洞"))
        assertTrue("不许耗满预算：${clock.now}", clock.now < 2000)
    }

    /**
     * 一直等不到：失败原因要写清"对端没报 endpoint"（而不是笼统的"超时"）。
     *
     * 怎么让它红过：把超时那一句换成固定串"连接超时"，本用例断言红。
     */
    @Test
    fun timeoutNamesWhatWasMissing() {
        val clock = FakeClock()
        val fake = FakeSignaling()
        fake.nullFirst = 100
        val result = fake.exchange(clock, waitMs = 100)
        val failure = result as PunchExchange.Result.Failure
        assertTrue(failure.reason, failure.reason.contains("对端没有报 endpoint"))
    }

    /**
     * 信令拒绝（例如会话不匹配）要原样带出 code/message：这是唯一能解释"为什么没打成"的证据。
     *
     * 怎么让它红过：删掉 `Reply.Error` 分支，本用例变成超时失败，code 丢失。
     */
    @Test
    fun signalingErrorSurfacesCode() {
        val clock = FakeClock()
        val fake = FakeSignaling()
        fake.incoming.addLast(Reply.Error("PUNCH_REJECTED", "会话不匹配", 0))
        val result = fake.exchange(clock)
        val failure = result as PunchExchange.Result.Failure
        assertTrue(failure.reason, failure.reason.contains("PUNCH_REJECTED"))
        assertTrue(failure.reason, failure.reason.contains("会话不匹配"))
    }

    /**
     * 线上格式与 schema 同名字段：`Msg.punchOffer` 编出来的 JSON 必须能被 `Msg.parse` 原样读回。
     *
     * 怎么让它红过：把 `PunchEndpoint.toJson` 的 `observed_port` 写成 `observedPort`，
     * 解析侧读到 0，本用例的端口断言红（这类错在两端各写一份时最典型）。
     */
    @Test
    fun endpointRoundTripsThroughTheWire() {
        val text = Msg.punchOffer("sess-9", local())
        val parsed = Reply.parse(text) as Reply.Punch
        assertEquals("sess-9", parsed.sessionId)
        val endpoint = parsed.endpoint!!
        assertEquals(local().observedAddr, endpoint.observedAddr)
        assertEquals(local().observedPort, endpoint.observedPort)
        assertEquals(local().localAddr, endpoint.localAddr)
        assertEquals(local().localPort, endpoint.localPort)
        assertEquals(local().mapping, endpoint.mapping)
        assertEquals(local().ticket, endpoint.ticket)
        assertTrue(endpoint.supports)
    }
}
