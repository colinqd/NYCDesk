package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 换网之后的重连（2026-12-07 现场：用户一换网就废）。
 *
 * 判据有两条：
 *   1. **映射必须重新探测**：NAT 映射按 socket 算，换网之后旧映射已经不存在；重连如果复用
 *      上一场的 srflx，等于对着一个已经关掉的洞打三秒。所以第二次尝试必须在**新 socket** 上
 *      重新发 STUN（[P2pChannel.attempt] 每次都拿一张新 io），这里把这件事钉成断言。
 *   2. 面板必须说清这次走的是**打洞/中继/直连**哪一条、以及原因（[ReconnectPath]）——
 *      "已重连"三个字对用户没有任何用。
 */
class ReconnectReprobeTest {

    private fun offer() = P2pChannel.Offer(
        stunTargets = listOf(PunchAddress("stun.example", 3478)),
        signalingHost = "signal.example",
        peerObserved = PunchAddress("203.0.113.77", 51000),
        peerLocal = PunchAddress("", 0),
        peerSupports = true,
        peerMapping = NatMapping.EndpointIndependent,
        localMapping = NatMapping.EndpointIndependent,
        ticket = 0x0BADC0DE11223344L,
        stunTimeoutMs = 500,
    )

    private fun UdpIo.sentStun(): Boolean = (this as ScriptedIo).sent.any { sent ->
        sent.bytes.size == Stun.HEADER_BYTES &&
            sent.bytes[0] == 0x00.toByte() &&
            sent.bytes[1] == 0x01.toByte()
    }

    /**
     * 两次尝试 = 两张 socket，各自都要重新发 STUN。
     *
     * 怎么让它红过：在 [P2pChannel.Offer] 上加一个字段缓存上一次的 [StunProbeResult] 并跳过
     * 探测（或者在 attempt 里"上一次成功过就不再探"）→ 第二次的 io 用不到 STUN，本用例红。
     */
    @Test
    fun `重连在新 socket 上重新探测 STUN，不复用上一场的映射`() {
        val clock = FakeClock()
        val first = ScriptedIo(clock)
        val second = ScriptedIo(clock)
        // 两个 STUN 候选都不回包：attempt 会在 Stage.Stun 失败，但**探测这件事发生过**。
        val before = P2pChannel.attempt(offer(), openIo = { first }, nowMs = { clock.now })
        val after = P2pChannel.attempt(offer(), openIo = { second }, nowMs = { clock.now })
        assertTrue(before is P2pChannel.Outcome.Unavailable)
        assertTrue(after is P2pChannel.Outcome.Unavailable)
        assertEquals(P2pChannel.Stage.Stun, (before as P2pChannel.Outcome.Unavailable).stage)
        assertEquals(P2pChannel.Stage.Stun, (after as P2pChannel.Outcome.Unavailable).stage)
        assertTrue("第一次必须真的发了 STUN", first.sentStun())
        assertTrue("换网之后这张新 socket 上必须重新发 STUN（映射可能变了）", second.sentStun())
        assertTrue("两次用的不是同一张 socket", first !== second)
    }

    // ---------------- 面板那一行 ----------------

    @Test
    fun `三态：打洞优先于中继，中继优先于直连`() {
        assertEquals(ReconnectPath.PUNCHED, ReconnectPath.kind(udpPunched = true, viaRelay = true))
        assertEquals(ReconnectPath.RELAY, ReconnectPath.kind(udpPunched = false, viaRelay = true))
        assertEquals(ReconnectPath.DIRECT, ReconnectPath.kind(udpPunched = false, viaRelay = false))
    }

    @Test
    fun `首次连接不显示重连行，重连才带原因`() {
        assertEquals("", ReconnectPath.line(0, ReconnectPath.PUNCHED, "rtt=120"))
        assertEquals(
            "重连：打洞 reason=rtt=120",
            ReconnectPath.line(1, ReconnectPath.PUNCHED, "rtt=120"),
        )
        assertEquals(
            "重连：中继 reason=relay=tried=[2408::1]:8443(no_route)",
            ReconnectPath.line(2, ReconnectPath.RELAY, "relay=tried=[2408::1]:8443(no_route)"),
        )
        assertEquals("重连：直连", ReconnectPath.line(3, ReconnectPath.DIRECT, null))
        assertEquals("重连：直连", ReconnectPath.line(3, ReconnectPath.DIRECT, "  "))
    }

    @Test
    fun `失败行里的稳定原因会被取出来`() {
        assertEquals(
            "stun_unreachable",
            ReconnectPath.reasonOf("path=udp_fallback stage=stun reason=stun_unreachable stun=none"),
        )
        assertEquals("punch_symmetric", ReconnectPath.reasonOf("path=udp_failed stage=punch reason=punch_symmetric"))
        assertNull(ReconnectPath.reasonOf(null))
        assertNull(ReconnectPath.reasonOf("   "))
        // 没有 reason= 的整行原样留着：宁可长一点，也别把原因丢掉。
        assertEquals("path=udp_punched", ReconnectPath.reasonOf("path=udp_punched"))
    }
}
