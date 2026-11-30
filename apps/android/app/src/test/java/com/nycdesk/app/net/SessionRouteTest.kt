package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 路由判定的单测：四种状态的边界，以及「不再把隧道说成未分流」这条口径。
 *
 * 为什么这条值得单测：原来那行文案读的是 `negotiatedAlpn`，而我们的 muxd 不回选 ALPN，
 * 于是判据恒为 false —— 2026-11-30 用户现场明明走在隧道里（服务器日志
 * `route=tunnel(alpn) sni="nycdesk-tunnel.local"`），面板却写「未分流（直连信令）」，
 * 他据此去找"分流为什么坏了"，方向从一开始就是错的。
 */
class SessionRouteTest {

    @Test
    fun relayWinsOverEverythingElse() {
        val kind = SessionRoute.classify(
            viaRelay = true,
            candidateKind = "host",
            addr = "192.168.1.10",
            metaSent = true,
        )
        assertEquals(SessionRouteKind.RELAY, kind)
        assertTrue(SessionRoute.label(kind).startsWith("中继"))
    }

    @Test
    fun hostCandidateIsDirect() {
        // kind=host = 被控端登记的是它自己的本机地址，这条连接没有经过服务器。
        assertEquals(
            SessionRouteKind.DIRECT,
            SessionRoute.classify(viaRelay = false, candidateKind = "host", addr = "203.0.113.9", metaSent = true),
        )
    }

    @Test
    fun privateAddressIsDirectEvenWithoutKind() {
        // 老被控端可能不报 kind：私有地址本身就是"不经服务器"的证据。
        assertEquals(
            SessionRouteKind.DIRECT,
            SessionRoute.classify(viaRelay = false, candidateKind = "", addr = "10.1.2.3", metaSent = true),
        )
    }

    @Test
    fun publicCandidateWithMetaIsTunnel() {
        assertEquals(
            SessionRouteKind.TUNNEL,
            SessionRoute.classify(viaRelay = false, candidateKind = "srflx", addr = "203.0.113.9", metaSent = true),
        )
    }

    @Test
    fun missingMetaIsReportedAsNotSent() {
        // 明文调试路径：本端没设 ALPN/SNI，这时说"已分流"就是撒谎。
        assertEquals(
            SessionRouteKind.NO_META,
            SessionRoute.classify(viaRelay = false, candidateKind = "srflx", addr = "203.0.113.9", metaSent = false),
        )
    }

    @Test
    fun labelsDoNotClaimThePeerChose() {
        val tunnel = SessionRoute.label(SessionRouteKind.TUNNEL)
        assertTrue(tunnel.contains("已分流"))
        // 必须写清"对端未回选、属设计如此"，否则用户会去查一个不存在的失败。
        assertTrue(tunnel.contains("对端未回选"))
        // 旧的误导性措辞不许再出现。
        assertFalse(tunnel.contains("直连信令"))
        assertFalse(SessionRoute.label(SessionRouteKind.NO_META).contains("直连信令"))
    }

    @Test
    fun privateAddressRanges() {
        assertTrue(SessionRoute.isPrivateAddress("192.168.1.10"))
        assertTrue(SessionRoute.isPrivateAddress("10.0.0.5"))
        assertTrue(SessionRoute.isPrivateAddress("172.16.3.4"))
        assertTrue(SessionRoute.isPrivateAddress("172.31.255.255"))
        assertTrue(SessionRoute.isPrivateAddress("127.0.0.1"))
        assertTrue(SessionRoute.isPrivateAddress("169.254.1.1"))
        assertTrue(SessionRoute.isPrivateAddress("::1"))
        assertTrue(SessionRoute.isPrivateAddress("fe80::1"))
        // 不是私有：172.32.x、公网地址、主机名（不猜）。
        assertFalse(SessionRoute.isPrivateAddress("172.32.0.1"))
        assertFalse(SessionRoute.isPrivateAddress("203.0.113.9"))
        assertFalse(SessionRoute.isPrivateAddress("desk-top.local"))
        assertFalse(SessionRoute.isPrivateAddress(""))
        assertFalse(SessionRoute.isPrivateAddress("999.1.1.1"))
    }
}
