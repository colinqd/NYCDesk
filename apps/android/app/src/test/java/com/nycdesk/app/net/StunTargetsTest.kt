package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.Assert.assertThrows

/**
 * STUN 目标的可配置性（NYCD-158，Captain 裁决 3）。
 *
 * 现场背景：用户把服务器跑在手机上并暴露到公网，TCP 8443 通、**UDP 3478 没开**。
 * 于是"STUN 只能取信令主机"这条缺省等于断掉了自测打洞的唯一路径 —— 配置项让
 * "信令走国内手机节点、STUN 走另一台能用的机器"成立，用户不必等路由器放行 UDP。
 *
 * 两条判据：**配置优先**、**写错要报错不要猜**。
 */
class StunTargetsTest {

    private fun config(json: String) = EndpointConfig.parseEndpoint(json)

    /**
     * 配置里的 STUN 与信令主机不同时必须用配置值（Captain 的验收原话）。
     *
     * 怎么让它红过：把 [StunTargets.resolve] 里的 `configured?.takeIf { it.valid }` 删掉
     * （永远返回缺省），本用例第一条断言变成 `1.2.3.4`（信令主机），红。
     */
    @Test
    fun configuredStunWinsOverSignalingHost() {
        val endpoint = config("""{"host":"119.166.153.113","port":8443,"stun":"100.27.204.28:3478"}""")
        assertEquals(PunchAddress("100.27.204.28", 3478), endpoint.stun)
        val target = StunTargets.resolve(endpoint.stun, endpoint.host)
        assertEquals("100.27.204.28", target.host)
        assertEquals(3478, target.port)
        // 面板那一段要能看出这一条是配置来的，而不是缺省。
        val line = StunTargets.describe(target, endpoint.host)
        assertTrue(line, line.contains("stun=100.27.204.28:3478(config)"))
    }

    /**
     * 没配 STUN：落到「信令主机 : 3478」，并标 `(default)`。
     *
     * 怎么让它红过：把缺省端口改成 3479，本用例端口断言红。
     */
    @Test
    fun absentStunFallsBackToSignalingHostAndDefaultPort() {
        val endpoint = config("""{"host":"119.166.153.113","port":8443}""")
        assertNull(endpoint.stun)
        val target = StunTargets.resolve(endpoint.stun, endpoint.host)
        assertEquals("119.166.153.113", target.host)
        assertEquals(StunTargets.DEFAULT_PORT, target.port)
        assertTrue(StunTargets.describe(target, endpoint.host).endsWith("(default)"))
    }

    /**
     * 写错的 STUN 地址要当场报错，不许"猜一个"——猜错的后果是静默 `stun_unreachable`，
     * 用户会去查网络而不是查配置。
     *
     * 怎么让它红过：把 `parseStun` 里的 `throw ConfigException` 换成 `return null`，
     * 本用例三条断言（异常/消息）全红。
     */
    @Test
    fun malformedStunIsRejectedWithAClearMessage() {
        val bad = assertThrows(EndpointConfig.ConfigException::class.java) {
            config("""{"host":"119.166.153.113","port":8443,"stun":"100.27.204.28"}""")
        }
        assertTrue(bad.message!!, bad.message!!.contains("stun 不是合法的 host:port"))
        val notString = assertThrows(EndpointConfig.ConfigException::class.java) {
            config("""{"host":"119.166.153.113","port":8443,"stun":3478}""")
        }
        assertTrue(notString.message!!, notString.message!!.contains("必须是 \"host:port\" 字符串"))
    }

    /**
     * 配置里那条无效（端口越界）时回落缺省，不再抛一次：解析层已经报过错了，
     * 这一层再抛只会把"连不上"变成"配置异常"。
     *
     * 怎么让它红过：把 `takeIf { it.valid }` 去掉，本用例会拿到端口 0 的目标。
     */
    @Test
    fun invalidConfiguredTargetFallsBack() {
        val target = StunTargets.resolve(PunchAddress("100.27.204.28", 0), "119.166.153.113")
        assertEquals("119.166.153.113", target.host)
        assertEquals(StunTargets.DEFAULT_PORT, target.port)
    }

    /**
     * 打洞那一行要带 `stun=`：用户截图时一眼能看出这次打的是哪个 STUN。
     *
     * 怎么让它红过：把 `P2pChannel` 成功行里的 `stun=…` 删掉，本断言红。
     */
    @Test
    fun punchedLineNamesTheStunTarget() {
        val clock = FakeClock()
        val io = ScriptedIo(clock)
        io.onSend = reply@ { sent ->
            val bytes = sent.bytes
            if (bytes.size == Stun.HEADER_BYTES && bytes[1] == 0x01.toByte()) {
                val txid = bytes.copyOfRange(8, 20)
                if (sent.port == 3478) {
                    io.replyAfter(10, stunSuccess(txid, "198.51.100.5", 62000, other = "203.0.113.200:3479"))
                } else {
                    io.replyAfter(10, stunSuccess(txid, "198.51.100.5", 62000))
                }
            } else {
                val punch = P2pWire.decodePunchDatagram(bytes, expectedTicket = 0x51L)
                if (punch != null && punch.kind == P2pWire.PUNCH_KIND_PROBE) {
                    io.replyAfter(10, P2pWire.encodePunchDatagram(P2pWire.PUNCH_KIND_PROBE, 3, 0x51L),
                        "203.0.113.77", 51000)
                    io.replyAfter(10, P2pWire.encodePunchDatagram(P2pWire.PUNCH_KIND_ACK, punch.token, 0x51L),
                        "203.0.113.77", 51000)
                }
            }
            Unit
        }
        val offer = P2pChannel.Offer(
            stunTargets = listOf(PunchAddress("100.27.204.28", 3478)),
            peerObserved = PunchAddress("", 0),
            peerLocal = PunchAddress("", 0),
            peerSupports = true,
            peerMapping = NatMapping.Unknown,
            localMapping = NatMapping.Unknown,
            ticket = 0x51L,
            // 对端端点由交换得到（与 MainActivity 的 onProbed 同一条路）。
            onProbed = {
                PunchPeer(
                    observed = PunchAddress("203.0.113.77", 51000),
                    local = PunchAddress("", 0),
                    supports = true,
                    mapping = NatMapping.EndpointIndependent,
                )
            },
        )
        val outcome = P2pChannel.attempt(offer, openIo = { io }, nowMs = { clock.now })
        val punched = outcome as P2pChannel.Outcome.Punched
        assertTrue(punched.line, punched.line.contains("stun=100.27.204.28:3478"))
        punched.socket.close()
    }
}
