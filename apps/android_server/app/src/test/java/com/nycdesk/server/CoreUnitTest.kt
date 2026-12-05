package com.nycdesk.server

import com.nycdesk.server.core.LogRing
import com.nycdesk.server.core.NetworkAddresses
import com.nycdesk.server.core.RelaySecret
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

class RelaySecretTest {

    @get:Rule
    val temp = TemporaryFolder()

    @Test
    fun `首次生成 64 位 hex 并落盘`() {
        val file = File(temp.root, "relay.secret")
        val secret = RelaySecret.ensure(file)
        assertEquals(64, secret.length)
        assertTrue(secret, secret.all { it.isDigit() || it in 'a'..'f' })
        assertEquals(secret, file.readText().trim())
    }

    @Test
    fun `再次启动复用同一把密钥`() {
        val file = File(temp.root, "relay.secret")
        val first = RelaySecret.ensure(file)
        val second = RelaySecret.ensure(file)
        assertEquals("换密钥 = 所有已签发的票作废，正在会话的两端会一起掉线", first, second)
    }

    @Test
    fun `文件内容不合法时重新生成`() {
        val file = File(temp.root, "relay.secret")
        file.writeText("too-short\n")
        val secret = RelaySecret.ensure(file)
        assertEquals(64, secret.length)
        assertTrue(RelaySecret.isValid(secret))
    }

    @Test
    fun `isValid 只认 64 位十六进制`() {
        assertTrue(RelaySecret.isValid("a".repeat(64)))
        assertFalse(RelaySecret.isValid("a".repeat(63)))
        assertFalse(RelaySecret.isValid("z".repeat(64)))
        assertFalse(RelaySecret.isValid(""))
    }
}

class LogRingTest {

    @Test
    fun `只保留最近 N 行`() {
        val ring = LogRing(capacity = 200)
        for (index in 1..250) {
            ring.append("muxd", "line-$index")
        }
        assertEquals(200, ring.size())
        val lines = ring.snapshot()
        assertTrue(lines.first(), lines.first().endsWith("line-51"))
        assertTrue(lines.last(), lines.last().endsWith("line-250"))
    }

    @Test
    fun `tail 取最后几行`() {
        val ring = LogRing(capacity = 20)
        for (index in 1..10) ring.append("relay", "l$index")
        assertEquals(listOf("l8", "l9", "l10"), ring.tail(3).map { it.substringAfter("] ") })
        assertEquals(10, ring.tail(50).size)
    }

    @Test
    fun `超长单行被截断，不会吃掉整个缓冲`() {
        val ring = LogRing(capacity = 5)
        ring.append("cert", "x".repeat(LogRing.MAX_LINE_CHARS + 500))
        assertTrue(ring.snapshot().single().endsWith("（已截断）"))
    }

    @Test
    fun `每行带来源与时间戳`() {
        val ring = LogRing(capacity = 5, clock = { 0L })
        ring.append("muxd", "event=muxd_ready")
        val line = ring.snapshot().single()
        // 只钉形状不钉时区：这行是给人看的时间戳，跨机器跑测试时不能依赖本机时区。
        val stamp = line.substringBefore(" ")
        assertEquals(12, stamp.length) // HH:mm:ss.SSS
        assertEquals(2, stamp.count { it == ':' })
        assertTrue(line, line.endsWith("[muxd] event=muxd_ready"))
    }
}

class NetworkAddressesTest {

    @Test
    fun `地址分类覆盖手机真实会遇到的那几种`() {
        assertEquals(NetworkAddresses.Kind.IPV4_PRIVATE, NetworkAddresses.classify("192.168.110.7"))
        assertEquals(NetworkAddresses.Kind.IPV4_PRIVATE, NetworkAddresses.classify("10.1.2.3"))
        assertEquals(NetworkAddresses.Kind.IPV4_PRIVATE, NetworkAddresses.classify("172.20.0.1"))
        assertEquals(NetworkAddresses.Kind.IPV4_CGNAT, NetworkAddresses.classify("100.64.7.1"))
        assertEquals(NetworkAddresses.Kind.IPV4_PUBLIC, NetworkAddresses.classify("203.0.113.9"))
        assertEquals(NetworkAddresses.Kind.LINK_LOCAL, NetworkAddresses.classify("169.254.1.1"))
        assertEquals(NetworkAddresses.Kind.LOOPBACK, NetworkAddresses.classify("127.0.0.1"))
        assertEquals(NetworkAddresses.Kind.IPV6_GLOBAL, NetworkAddresses.classify("2408:8207:1234::1"))
        assertEquals(NetworkAddresses.Kind.IPV6_ULA, NetworkAddresses.classify("fd00::1"))
        assertEquals(NetworkAddresses.Kind.LINK_LOCAL, NetworkAddresses.classify("fe80::1"))
        assertEquals(NetworkAddresses.Kind.LOOPBACK, NetworkAddresses.classify("::1"))
    }

    @Test
    fun `公网 IPv6 优先，其次是局域网 IPv4，运营商 NAT 垫底`() {
        val ranked = NetworkAddresses.rank(
            listOf("100.64.7.1", "192.168.1.5", "2408:8207:1234::1", "fe80::1", "127.0.0.1"),
        )
        assertEquals(
            listOf("2408:8207:1234::1", "192.168.1.5", "fe80::1", "100.64.7.1", "127.0.0.1"),
            ranked,
        )
    }

    @Test
    fun `只有运营商 NAT 时给出的是可照做的说明而不是一个地址`() {
        val hosts = listOf("100.64.7.1", "fe80::1")
        assertNull(NetworkAddresses.preferred(hosts))
        val warning = NetworkAddresses.reachabilityWarning(hosts)!!
        assertTrue(warning, warning.contains("100.64.0.0/10"))
        assertTrue(warning, warning.contains("同一个局域网"))
        assertTrue(warning, warning.contains("公网 IPv6"))
    }

    @Test
    fun `有局域网地址时没有警告`() {
        assertNull(NetworkAddresses.reachabilityWarning(listOf("192.168.1.5", "100.64.7.1")))
        assertEquals("192.168.1.5", NetworkAddresses.preferred(listOf("192.168.1.5", "100.64.7.1")))
    }

    @Test
    fun `IPv6 显示时加方括号，免得被当成端口分隔`() {
        assertTrue(NetworkAddresses.display("2408:8207::1", 8443).startsWith("[2408:8207::1]:8443"))
        assertTrue(NetworkAddresses.display("192.168.1.5", 8443).startsWith("192.168.1.5:8443"))
    }
}
