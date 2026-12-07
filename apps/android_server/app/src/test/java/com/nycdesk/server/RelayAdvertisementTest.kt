package com.nycdesk.server

import com.nycdesk.server.core.RelayAdvertisement
import org.junit.Assert.*
import org.junit.Test

/**
 * 中继广告地址的判定。
 *
 * 这组用例钉的是 2026-12-07 现场事故的正反面：**设备自己有哪些地址，不能决定广告地址**。
 * 把那版「没配就挑一个本机地址」的实现放回来，第一条必红。
 */
class RelayAdvertisementTest {

    private fun advertised(decision: RelayAdvertisement.Decision): RelayAdvertisement.Decision.Advertise {
        assertTrue("期望 Advertise，实际是 $decision", decision is RelayAdvertisement.Decision.Advertise)
        return decision as RelayAdvertisement.Decision.Advertise
    }

    @Test
    fun `设备只有公网 IPv6 时不配就关闭中继`() {
        // 现场那台手机的实际地址形态：运营商全局 IPv6 + 一个局域网 IPv4。
        val device = listOf("2408:8215:f1c:8980:c5a:b89a:7593:afd6", "192.168.110.23")
        val decision = RelayAdvertisement.resolve("", device, 8443)

        assertTrue("实际是 $decision", decision is RelayAdvertisement.Decision.Disabled)
        val reason = (decision as RelayAdvertisement.Decision.Disabled).reason
        assertTrue(reason, reason.contains("中继因此关闭"))
        assertTrue("理由里要点明本机地址不能用：$reason", reason.contains("本机地址"))
    }

    @Test
    fun `配置的域名带端口时原样下发且无警告`() {
        val decision = advertised(RelayAdvertisement.resolve(" aisvr.asia:9443 ", emptyList(), 8443))
        assertEquals("aisvr.asia", decision.host)
        assertEquals(9443, decision.port)
        assertEquals(emptyList<String>(), decision.warnings)
    }

    @Test
    fun `配置没写端口时用入口端口`() {
        val decision = advertised(RelayAdvertisement.resolve("119.166.153.113", emptyList(), 18443))
        assertEquals(18443, decision.port)
    }

    @Test
    fun `https 前缀与路径被剥掉`() {
        val decision = advertised(
            RelayAdvertisement.resolve("https://aisvr.asia:8443/relay?ticket=1", emptyList(), 9000),
        )
        assertEquals("aisvr.asia", decision.host)
        assertEquals(8443, decision.port)
    }

    @Test
    fun `填了本机局域网地址时接受但两条警告`() {
        val decision = advertised(
            RelayAdvertisement.resolve("192.168.1.23:8443", listOf("192.168.1.23"), 8443),
        )
        assertEquals(2, decision.warnings.size)
        assertTrue(decision.warnings.toString(), decision.warnings.any { it.contains("填的是本机地址") })
        assertTrue(decision.warnings.toString(), decision.warnings.any { it.contains("局域网 IPv4") })
    }

    @Test
    fun `方括号 IPv6 写法解析出地址与端口`() {
        val parsed = RelayAdvertisement.parseEndpoint("[2408:8215::1]:9443", 8443)
        assertEquals("2408:8215::1", parsed?.first)
        assertEquals(9443, parsed?.second)
    }

    @Test
    fun `空白输入解析为未配置而不是回环`() {
        assertNull(RelayAdvertisement.parseEndpoint("   ", 8443))
    }
}
