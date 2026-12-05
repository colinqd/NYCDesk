package com.nycdesk.server

import com.nycdesk.server.core.PortChecks
import com.nycdesk.server.core.ServerPorts
import com.nycdesk.server.core.SystemPortProbe
import com.nycdesk.server.support.FakeProbe
import org.junit.Assert.*
import org.junit.Test
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.ServerSocket

class PortChecksTest {

    @Test
    fun `端口空闲时没有任何阻断项`() {
        val probe = FakeProbe()
        assertTrue(PortChecks.blocking(probe, ServerPorts(), ipv6 = false).isEmpty())
    }

    @Test
    fun `入口被占用时报出端口与可照做的动作`() {
        val probe = FakeProbe().apply { occupy("tcp", "0.0.0.0", 8443) }
        val conflicts = PortChecks.blocking(probe, ServerPorts(), ipv6 = false)
        assertEquals(1, conflicts.size)
        val message = conflicts.single().message()
        assertTrue(message, message.contains("8443/tcp"))
        assertTrue(message, message.contains("Address already in use"))
        assertTrue("必须给出可照做的动作：$message", message.contains("换一个端口"))
        assertTrue(message, message.contains("先停掉占着它的应用"))
    }

    @Test
    fun `信令与中继的冲突按回环探测而不是按通配地址`() {
        // 信令绑 127.0.0.1:9443，若只在 0.0.0.0:9443 上占着，它其实绑得上；
        // 反过来才是冲突。这两条把探测地址钉死，免得以后有人图省事全用 0.0.0.0。
        val loopbackBusy = FakeProbe().apply { occupy("tcp", "127.0.0.1", 9443) }
        assertEquals(1, PortChecks.blocking(loopbackBusy, ServerPorts(), ipv6 = false).size)

        val wildcardBusy = FakeProbe().apply { occupy("tcp", "0.0.0.0", 9443) }
        assertTrue(PortChecks.blocking(wildcardBusy, ServerPorts(), ipv6 = false).isEmpty())
    }

    @Test
    fun `IPv6 形态下探测双冒号通配地址而不是 0点0点0点0`() {
        val probe = FakeProbe().apply { occupy("tcp", "::", 8443) }
        assertEquals(1, PortChecks.blocking(probe, ServerPorts(), ipv6 = true).size)
        assertTrue(PortChecks.blocking(probe, ServerPorts(), ipv6 = false).isEmpty())
    }

    @Test
    fun `STUN 备用端口被占只是警告不阻断`() {
        val probe = FakeProbe().apply { occupy("udp", "0.0.0.0", 3479) }
        assertTrue(PortChecks.blocking(probe, ServerPorts(), ipv6 = false).isEmpty())
        val warnings = PortChecks.warnings(probe, ServerPorts(), ipv6 = false)
        assertEquals(1, warnings.size)
        assertTrue(warnings.single(), warnings.single().contains("3479"))
        assertTrue(warnings.single(), warnings.single().contains("Unknown"))
    }

    @Test
    fun `备用端口空闲时没有警告`() {
        assertTrue(PortChecks.warnings(FakeProbe(), ServerPorts(), ipv6 = false).isEmpty())
    }
}

/**
 * 探针本身有没有在探测 —— 用真 socket 证一遍。
 *
 * 这条测试的价值不在覆盖，而在**防止假绿**：假探针（[FakeProbe]）由测试自己填，
 * 如果 [SystemPortProbe] 其实什么都没绑，控制器那几条用例照样全绿。
 */
class RealPortProbeTest {

    @Test
    fun `真的占着端口时探测必须报冲突`() {
        val server = ServerSocket(0, 1, InetAddress.getByName("127.0.0.1"))
        val port = server.localPort
        try {
            assertNotNull("127.0.0.1:$port 明明被自己占着，探测却说可绑", SystemPortProbe.tcp("127.0.0.1", port))
        } finally {
            server.close()
        }
        // 反方向也要成立：关掉之后必须变成可绑，否则「永远报冲突」的探针也能让上一条变绿。
        assertNull("端口已关，探测仍说被占", SystemPortProbe.tcp("127.0.0.1", port))
    }

    @Test
    fun `UDP 探测不会因为 SO_REUSEADDR 而假绿`() {
        DatagramSocket(null).use { socket ->
            socket.reuseAddress = false
            socket.bind(InetSocketAddress(InetAddress.getByName("0.0.0.0"), 0))
            val port = socket.localPort
            assertNotNull("UDP $port 被占着，探测却说可绑（SO_REUSEADDR 没关？）", SystemPortProbe.udp("0.0.0.0", port))
        }
    }
}
