package com.nycdesk.app.net

import com.nycdesk.app.protocol.Msg
import com.nycdesk.app.protocol.PunchEndpoint
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 打洞票据的**取值契约**：非负、非零的 u64。
 *
 * 现场（2026-12-21，F1 的第二条独立根因）：主控端用 `SecureRandom().nextLong()` 生成票据，
 * 约一半的随机值是负数；`PunchEndpoint.ticket` 在 wire 上是 u64，服务端
 * `json.Unmarshal` 直接报
 * `cannot unmarshal number -8123456789012345678 into Go struct field PunchEndpoint.endpoint.ticket of type uint64`，
 * 整条 punch_offer 被拒。症状与「打洞没成」完全一样（客户端只看到一次失败），
 * 只有恰好非负的那一次才成功 —— 这就是「时好时坏」的来源。
 *
 * 为什么用固定随机源而不是跑真随机：真随机要跑很多次才可能撞上负数，而这里要钉的是
 * **任意输入下的输出范围**（含 MIN_VALUE 这种极端值），一次就够。
 */
class P2pTicketTest {

    /** 固定返回同一个值的随机源：把「负数输入」变成确定性输入。 */
    private class FixedRandom(private val value: Long) : java.util.Random() {
        override fun nextLong(): Long = value
    }

    @Test
    fun `票据永远非负非零——负数会被服务端当 uint64 拒掉`() {
        for (raw in listOf(Long.MIN_VALUE, -8123456789012345678L, -1L, 0L, 1L, Long.MAX_VALUE)) {
            val ticket = P2pWire.newPunchTicket(FixedRandom(raw))
            assertTrue("raw=$raw → $ticket 必须非负（wire 上是 u64）", ticket >= 0)
            assertTrue("raw=$raw → $ticket 不许是 0（0 = 还没看到主控端的哨兵）", ticket > 0)
        }
    }

    @Test
    fun `真随机源跑一万次也不出负数或零`() {
        val random = java.security.SecureRandom()
        repeat(10_000) {
            val ticket = P2pWire.newPunchTicket(random)
            assertTrue("第 $it 次取到 $ticket", ticket > 0)
        }
    }

    @Test
    fun `票据进 punch_offer 的 JSON 时是纯数字，没有负号`() {
        // 走生产那条序列化路径（Msg.punchOffer），而不是自己拼一份 JSON。
        val ticket = P2pWire.newPunchTicket(FixedRandom(Long.MIN_VALUE))
        val text = Msg.punchOffer("sess-1", PunchEndpoint(ticket = ticket))
        assertTrue("票据要原样出现在 JSON 里：$text", text.contains("\"ticket\":$ticket"))
        assertFalse("负数票据会被服务端拒掉：$text", text.contains("\"ticket\":-"))
    }

    @Test
    fun `票据在打洞数据报里按 u64 往返一致`() {
        // 数据报那 8 字节本来就是 u64：这条钉的是「生成的非负值在两端读回来还是同一个数」。
        val ticket = P2pWire.newPunchTicket(FixedRandom(-1L))
        val datagram = P2pWire.encodePunchDatagram(P2pWire.PUNCH_KIND_PROBE, 7, ticket)
        val decoded = P2pWire.decodePunchDatagram(datagram, expectedTicket = ticket)
        assertNotNull("同一张票据必须能解回来", decoded)
        assertEquals(ticket, decoded!!.ticket)
        assertEquals(P2pWire.PUNCH_KIND_PROBE, decoded.kind)
    }
}
