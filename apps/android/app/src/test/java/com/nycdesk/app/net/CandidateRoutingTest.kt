package com.nycdesk.app.net

import com.nycdesk.app.protocol.Candidate
import com.nycdesk.app.net.CandidateRouting.Local
import com.nycdesk.app.net.CandidateRouting.Route
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 「这条候选值得拨吗」的验收（NYCD-144：换手机/换网络连不上）。
 *
 * 现场（2026-12-04，用户第二台手机 `.217`）：移动网络下，本机 `10.69.150.157`，
 * 被控端只公布了局域网候选 `192.168.110.228:7812`，App 照样拨了出去，6 秒后红字
 * `failed to connect to /192.168.110.228 (port 7812) from /10.69.150.157 (port 42610) after 6000ms`。
 * 蜂窝网络上那个地址根本不可达 —— 拨之前就能判定，不需要等超时。
 *
 * 造红的办法：把 [CandidateRouting.plan] 退回成"第一条可用候选一律 Direct"（骨架版就是这样），
 * `移动网络下不许直连局域网候选` 与 `局域网直连预算 2 秒` 立刻变红。
 */
class CandidateRoutingTest {

    private fun candidate(addr: String, port: Int = 7812, kind: String = "host") =
        Candidate(addr = addr, port = port, proto = "tcp", kind = kind, priority = 100)

    /** 移动网络（蜂窝）给的那一段：/30，且它在 RFC1918 里 —— 运营商 NAT 的典型形态。 */
    private val cellular = listOf(Local("10.69.150.157", 30))

    /** 家里 WiFi 的那一段。 */
    private val homeWifi = listOf(Local("192.168.110.55", 24))

    @Test
    fun `移动网络下不许直连局域网候选`() {
        val plan = CandidateRouting.plan(listOf(candidate("192.168.110.228")), cellular)
        assertNotNull("候选本身是合法的（端口在内）", plan.candidate)
        assertEquals(
            "本机 10.69.150.157 与 192.168.110.228 不在同一网段：这条只能走中继，拨出去必然超时",
            Route.Relay,
            plan.route,
        )
        assertTrue(plan.relayRequired)
    }

    @Test
    fun `同一 WiFi 下直连局域网候选`() {
        val plan = CandidateRouting.plan(listOf(candidate("192.168.110.228")), homeWifi)
        assertEquals(Route.Direct, plan.route)
        assertFalse(plan.relayRequired)
        assertEquals(
            "局域网直连的 TCP 预算必须是 2s（禁止 6 秒死等）",
            CandidateRouting.LAN_DIAL_TIMEOUT_MS,
            plan.dialTimeoutMs,
        )
    }

    @Test
    fun `公网候选照旧直连且保留长预算`() {
        val plan = CandidateRouting.plan(listOf(candidate("203.0.113.9", port = 8443)), cellular)
        assertEquals(Route.Direct, plan.route)
        assertEquals(CandidateRouting.WAN_DIAL_TIMEOUT_MS, plan.dialTimeoutMs)
    }

    @Test
    fun `回环候选在远端无意义`() {
        // 被控端把 127.0.0.1 登记成候选时，拨它等于拨自己 —— 既不是直连也不是中继。
        val plan = CandidateRouting.plan(listOf(candidate("127.0.0.1", port = 47777)), cellular)
        assertNull("回环候选不可用（只有这一条时整次连接应立刻失败）", plan.candidate)
        val loopback = CandidateRouting.plan(listOf(candidate("127.0.0.1")), listOf(Local("127.0.0.1", 8)))
        assertEquals("本机就是回环（单机联调）时照旧可拨", Route.Direct, loopback.route)
    }

    @Test
    fun `主机名候选不猜`() {
        // 老被控端可能报机器名：解析不了就没有网段可言，保持既有行为（直连）。
        val plan = CandidateRouting.plan(listOf(candidate("desk-pc.local")), cellular)
        assertEquals(Route.Direct, plan.route)
    }

    @Test
    fun `运营商 NAT 段也算私有`() {
        val plan = CandidateRouting.plan(listOf(candidate("100.64.1.2")), homeWifi)
        assertEquals("100.64.0.0_10 是运营商级 NAT，公网上不可达", Route.Relay, plan.route)
    }

    @Test
    fun `多条候选优先可直连的那条`() {
        val plan = CandidateRouting.plan(
            listOf(candidate("192.168.110.228"), candidate("203.0.113.9", port = 8443)),
            cellular,
        )
        assertEquals("203.0.113.9", plan.candidate?.addr)
        assertEquals(Route.Direct, plan.route)
    }

    @Test
    fun `端口越界的候选跳过`() {
        val plan = CandidateRouting.plan(
            listOf(candidate("192.168.110.228", port = 0), candidate("203.0.113.9", port = 65536)),
            cellular,
        )
        assertNull(plan.candidate)
        assertFalse(plan.usable)
        assertTrue("要说明失败原因", plan.reason.isNotBlank())
    }

    @Test
    fun `不可达文案说清怎么办`() {
        val text = CandidateRouting.unreachableMessage(candidate("192.168.110.228"), cellular)
        assertTrue("要点名候选地址：$text", text.contains("192.168.110.228:7812"))
        assertTrue("要说清这是局域网地址：$text", text.contains("局域网"))
        assertTrue("要给出两条出路：同一个 WiFi", text.contains("WiFi"))
        assertTrue("要给出两条出路：中继", text.contains("中继"))
        assertFalse("不许把底层异常原文抛给用户：$text", text.contains("failed to connect"))
    }

    // ------------------------------------------------------------------
    // 判不出来不许冒充"可直连"（NYCD-167：蜂窝网 + 信令模式停在「（直连）」）
    // ------------------------------------------------------------------

    @Test
    fun `IPv6 ULA 候选在蜂窝网下不许直拨`() {
        // 旧判据：`parseIpv4` 认不出来就返回 Direct —— 任何 IPv6 候选都被当成"直连"去拨。
        val plan = CandidateRouting.plan(listOf(candidate("fd00:1234:5678::20")), cellular)
        assertEquals(
            "ULA 只在同一条链路上有意义：本机 10.69.150.157 不在它那个 /64",
            Route.Relay,
            plan.route,
        )
        assertTrue(plan.relayRequired)
    }

    @Test
    fun `IPv6 链路本地候选在蜂窝网下不许直拨`() {
        val plan = CandidateRouting.plan(listOf(candidate("fe80::1")), cellular)
        assertEquals(Route.Relay, plan.route)
    }

    @Test
    fun `同一个 64 的 IPv6 ULA 候选可直连`() {
        val local = listOf(Local("fd00:1234:5678::10", 64))
        val plan = CandidateRouting.plan(listOf(candidate("fd00:1234:5678::20")), local)
        assertEquals(Route.Direct, plan.route)
        assertTrue("同 /64 就是同一条链路：${plan.reason}", plan.directConfirmed)
    }

    @Test
    fun `公网 IPv6 候选照旧直拨`() {
        val plan = CandidateRouting.plan(listOf(candidate("2408:8215:f1c:8980::1")), cellular)
        assertEquals(Route.Direct, plan.route)
        assertEquals(CandidateRouting.WAN_DIAL_TIMEOUT_MS, plan.dialTimeoutMs)
    }

    @Test
    fun `本机前缀不可用（0）时不许判成同网段`() {
        // 一个 /0 掩码等于声称整个互联网都在自己网段里 —— 这是 fail-open，
        // 现场表现就是面板写「（直连）」然后白等满一个预算。
        val bogus = listOf(Local("10.69.150.157", 0))
        val plan = CandidateRouting.plan(listOf(candidate("192.168.110.228")), bogus)
        assertEquals(Route.Relay, plan.route)
    }

    @Test
    fun `主机名候选不冒充已确认`() {
        val plan = CandidateRouting.plan(listOf(candidate("desk-pc.local")), cellular)
        assertEquals("解析不了就保持既有行为去拨", Route.Direct, plan.route)
        assertFalse(
            "判不出来只能说未确认：中继要并行准备，界面也不许写「（直连）」",
            plan.directConfirmed,
        )
    }
}
