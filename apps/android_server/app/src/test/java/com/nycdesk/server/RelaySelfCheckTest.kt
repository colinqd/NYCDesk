package com.nycdesk.server

import com.nycdesk.server.core.ExchangeResult
import com.nycdesk.server.core.RelayProbeResult
import com.nycdesk.server.core.RelayProbeSocket
import com.nycdesk.server.core.RelaySelfCheck
import org.junit.Assert.*
import org.junit.Test

/**
 * 中继自检的三态：收到回应 / 连上但静默 / 连不上。
 *
 * 现场需要的是「这一跳到底通没通」的可指认结论，所以三种形态必须互不混淆 ——
 * 把 Unreachable 和 Silent 合成一个「失败」，用户就没法区分「端口转发没做」与「服务端没分给 relay」。
 */
class RelaySelfCheckTest {

    private class ScriptedSocket(private val result: ExchangeResult) : RelayProbeSocket {
        val sent = mutableListOf<String>()
        var lastTarget: Pair<String, Int>? = null

        override fun exchange(host: String, port: Int, payload: ByteArray, timeoutMs: Int): ExchangeResult {
            lastTarget = host to port
            sent += String(payload, Charsets.US_ASCII)
            return result
        }
    }

    @Test
    fun `收到一行坏票就是通的`() {
        val socket = ScriptedSocket(ExchangeResult(connected = true, reply = "ERR bad_token", error = null))
        val result = RelaySelfCheck(socket).probe("aisvr.asia", 8443)

        assertEquals(RelayProbeResult.Replied("ERR bad_token"), result)
        assertTrue(result.succeeded())
        assertTrue(result.describe(), result.describe().startsWith("通了"))
        assertEquals("aisvr.asia" to 8443, socket.lastTarget)
    }

    @Test
    fun `前导以 N 开头且带唯一票号`() {
        // muxd 按首字节分流：必须是 'N'，否则这条探针会被当成信令流量。
        val first = ScriptedSocket(ExchangeResult(true, "ERR bad_token", null))
        val second = ScriptedSocket(ExchangeResult(true, "ERR bad_token", null))
        RelaySelfCheck(first).probe("127.0.0.1", 8443)
        RelaySelfCheck(second).probe("127.0.0.1", 8443)

        assertTrue(RelaySelfCheck.PREAMBLE.startsWith("NYCDESK-RELAY/1 "))
        assertTrue(first.sent.single().startsWith(RelaySelfCheck.PREAMBLE))
        assertTrue(first.sent.single().endsWith("\n"))
        assertNotEquals("两条探针的票号必须不同（否则无法在 relay 日志里对号）", first.sent, second.sent)
    }

    @Test
    fun `连不上时报不可达并带上原因`() {
        val socket = ScriptedSocket(ExchangeResult(false, null, "NoRouteToHostException: No route to host"))
        val result = RelaySelfCheck(socket).probe("2408:8215::1", 8443)

        assertTrue(result is RelayProbeResult.Unreachable)
        assertFalse(result.succeeded())
        assertTrue(result.describe(), result.describe().contains("NoRouteToHostException"))
    }

    @Test
    fun `连上了但没回应报静默`() {
        val socket = ScriptedSocket(ExchangeResult(connected = true, reply = null, error = null))
        val result = RelaySelfCheck(socket).probe("127.0.0.1", 8443)

        assertTrue("实际是 $result", result is RelayProbeResult.Silent)
        assertFalse(result.succeeded())
        assertTrue(result.describe(), result.describe().contains("没有返回任何字节"))
    }

    @Test
    fun `空目标直接跳过不发包`() {
        val socket = ScriptedSocket(ExchangeResult(true, "ERR bad_token", null))
        val result = RelaySelfCheck(socket).probe("  ", 8443)

        assertTrue(result is RelayProbeResult.Skipped)
        assertTrue(socket.sent.isEmpty())
    }
}
