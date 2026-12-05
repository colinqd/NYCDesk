package com.nycdesk.server

import com.nycdesk.server.core.ServerPorts
import org.junit.Assert.*
import org.junit.Test

class ServerPortsTest {

    @Test
    fun `默认端口与生产拓扑一致`() {
        val ports = ServerPorts()
        assertEquals(8443, ports.entry)
        assertEquals(9443, ports.signaling)
        assertEquals(9444, ports.relay)
        assertEquals(3478, ports.stun)
        // 备用端口由信令自己 +1 绑定（internal/stun/server.go 的 alternatePortOffset）
        assertEquals(3479, ports.stunAlternate)
        assertTrue(ports.problems().isEmpty())
    }

    @Test
    fun `两个服务抢同一个端口要在配置阶段就拒绝`() {
        val problems = ServerPorts(entry = 9443).problems()
        assertTrue(problems.toString(), problems.any { it.contains("入口端口与信令端口相同") })
    }

    @Test
    fun `1024 以下的端口在手机上绑不上`() {
        val problems = ServerPorts(entry = 443).problems()
        assertTrue(problems.toString(), problems.any { it.contains("443") && it.contains("非 root") })
    }

    @Test
    fun `STUN 备用端口撞上别的服务也要拒绝`() {
        // stun=8442 → alternate=8443，正好与默认入口端口冲突
        val problems = ServerPorts(stun = 8442).problems()
        assertTrue(problems.toString(), problems.any { it.contains("8443") && it.contains("备用端口") })
    }

    @Test
    fun `解析空输入退回默认值而不是当成非法`() {
        val parsed = ServerPorts.parse("", " ", "", "")
        assertTrue(parsed.toString(), parsed is ServerPorts.Parsed.Ok)
        assertEquals(ServerPorts(), (parsed as ServerPorts.Parsed.Ok).ports)
    }

    @Test
    fun `非数字输入报出是哪个字段`() {
        val parsed = ServerPorts.parse("8443", "abc", "9444", "3478")
        assertTrue(parsed is ServerPorts.Parsed.Invalid)
        val errors = (parsed as ServerPorts.Parsed.Invalid).errors
        assertTrue(errors.toString(), errors.any { it.contains("信令端口") && it.contains("abc") })
    }

    @Test
    fun `解析时把组合冲突原样报出来`() {
        val parsed = ServerPorts.parse("8443", "8443", "9444", "3478")
        assertTrue(parsed is ServerPorts.Parsed.Invalid)
        assertTrue((parsed as ServerPorts.Parsed.Invalid).errors.toString(), parsed.errors.any { it.contains("相同") })
    }
}
