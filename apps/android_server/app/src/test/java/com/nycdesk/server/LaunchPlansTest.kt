package com.nycdesk.server

import com.nycdesk.server.core.LaunchPlans
import com.nycdesk.server.core.NativeBinaries
import com.nycdesk.server.core.ServerPaths
import com.nycdesk.server.core.ServerPorts
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

class LaunchPlansTest {

    @get:Rule
    val temp = TemporaryFolder()

    private val paths: ServerPaths by lazy { ServerPaths(temp.newFolder("files")) }

    private fun fixture(
        ports: ServerPorts = ServerPorts(),
        host: String? = "192.168.1.23",
        advertisedPort: Int? = null,
        ipv6: Boolean = false,
    ) = LaunchPlans.plan(
        bin = NativeBinaries(File("/data/app/lib/arm64")),
        paths = paths,
        ports = ports,
        advertisedHost = host,
        advertisedPort = advertisedPort,
        ipv6 = ipv6,
    )

    /** 取 `-flag value` 形式参数的值；不存在返回 null。 */
    private fun value(argv: List<String>, flag: String): String? {
        val index = argv.indexOf(flag)
        return if (index >= 0 && index + 1 < argv.size) argv[index + 1] else null
    }

    private fun assertPair(argv: List<String>, flag: String, expected: String) =
        assertEquals("$flag 的值不对：$argv", expected, value(argv, flag))

    @Test
    fun `信令只绑回环且强制 TLS`() {
        val plan = fixture()
        assertTrue(plan.signaling.first().endsWith("libnycdesk-signaling.so"))
        assertPair(plan.signaling, "-listen", "127.0.0.1:9443")
        assertTrue(plan.signaling.contains("-require-tls"))
        assertPair(plan.signaling, "-tls-cert", paths.chainPem.absolutePath)
        assertPair(plan.signaling, "-tls-key", paths.keyPem.absolutePath)
        assertPair(plan.signaling, "-identity-store", paths.identityStore.absolutePath)
    }

    @Test
    fun `下发给客户端的中继地址必须是入口而不是中继自己的回环地址`() {
        // docs/ingress.md §3.5 记的那次线上事故：`--relay-addr` 写成 127.0.0.1 时，
        // 客户端会去拨自己的回环，现场表现为「中继建链失败（Timeout）」。
        val plan = fixture(ports = ServerPorts(entry = 18443), host = "203.0.113.9")
        assertPair(plan.signaling, "-relay-addr", "203.0.113.9")
        assertPair(plan.signaling, "-relay-port", "18443")
        assertPair(plan.signaling, "-relay-secret-env", LaunchPlans.RELAY_SECRET_ENV)
        // 中继自己仍然只听回环
        val relay = requireNotNull(plan.relay)
        assertPair(relay, "-listen", "127.0.0.1:9444")
    }

    @Test
    fun `IPv4 与 IPv6 的通配地址形态不同`() {
        assertPair(fixture(ipv6 = false).muxd, "-listen", "0.0.0.0:8443")
        assertPair(fixture(ipv6 = false).signaling, "-stun-addr", "0.0.0.0:3478")
        assertPair(fixture(ipv6 = true).muxd, "-listen", "[::]:8443")
        assertPair(fixture(ipv6 = true).signaling, "-stun-addr", "[::]:3478")
    }

    @Test
    fun `入口把信令与中继都指向回环`() {
        val plan = fixture(ports = ServerPorts(signaling = 19443, relay = 19444))
        assertPair(plan.muxd, "-signaling", "127.0.0.1:19443")
        assertPair(plan.muxd, "-relay", "127.0.0.1:19444")
        assertFalse("入口不该自己决定隧道", plan.muxd.contains("-sni-prefix"))
    }

    @Test
    fun `中继的密钥走文件而不是命令行`() {
        // 密钥进命令行会出现在任何能读 /proc 的地方；Go 侧也只为它留了 -secret-file。
        val relay = requireNotNull(fixture().relay)
        assertPair(relay, "-secret-file", paths.relaySecret.absolutePath)
        assertTrue(relay.none { it.length == RelaySecretLength && it.all { c -> c.isDigit() || c in 'a'..'f' } })
    }

    @Test
    fun `没配对外入口时中继根本不起也不下发地址`() {
        // 2026-12-07 现场事故的修法：以前 host 为空会退回回环/本机地址继续起中继，
        // 客户端被领着去拨一个它拨不到的地址。现在空 = 中继关闭，三处一起关。
        val plan = fixture(host = null)
        assertNull("没有对外入口就不该起中继", plan.relay)
        assertFalse(plan.relayEnabled)
        assertFalse("入口不该带 -relay：中继没起", plan.muxd.contains("-relay"))
        assertFalse("信令不该下发中继地址", plan.signaling.contains("-relay-addr"))
        assertNull(plan.advertisedHost)
        assertNull(plan.advertisedPort)
    }

    @Test
    fun `空白对外入口按没配处理`() {
        val plan = fixture(host = "   ")
        assertNull(plan.relay)
        assertFalse(plan.signaling.contains("-relay-addr"))
    }

    @Test
    fun `广告端口可以与会话入口端口不同`() {
        // 路由器把公网 9443 转到手机 8443 的场景：下发的必须是外面的端口。
        val plan = fixture(host = "aisvr.asia", advertisedPort = 9443)
        assertPair(plan.signaling, "-relay-addr", "aisvr.asia")
        assertPair(plan.signaling, "-relay-port", "9443")
        assertEquals(9443, plan.advertisedPort)
    }

    @Test
    fun `证书命令带上输出目录与 SAN 列表`() {
        val plan = fixture(host = "192.168.1.23")
        assertTrue(plan.certificate.first().endsWith("libnycdesk-cert.so"))
        assertPair(plan.certificate, "-out", paths.tlsDir.absolutePath)
        val hosts = value(plan.certificate, "-hosts")!!.split(",")
        assertEquals(listOf("127.0.0.1", "localhost", "192.168.1.23"), hosts)
    }

    @Test
    fun `证书 SAN 去重且回环总在最前`() {
        val hosts = LaunchPlans.hostsForCertificate(listOf("127.0.0.1", "192.168.1.23", "192.168.1.23"))
        assertEquals(listOf("127.0.0.1", "localhost", "192.168.1.23"), hosts)
    }

    private companion object {
        const val RelaySecretLength = 64
    }
}
