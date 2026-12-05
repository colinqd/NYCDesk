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
        host: String = "192.168.1.23",
        ipv6: Boolean = false,
    ) = LaunchPlans.plan(
        bin = NativeBinaries(File("/data/app/lib/arm64")),
        paths = paths,
        ports = ports,
        advertisedHost = host,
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
        assertPair(plan.relay, "-listen", "127.0.0.1:9444")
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
        val plan = fixture()
        assertPair(plan.relay, "-secret-file", paths.relaySecret.absolutePath)
        assertTrue(plan.relay.none { it.length == RelaySecretLength && it.all { c -> c.isDigit() || c in 'a'..'f' } })
    }

    @Test
    fun `没有对外地址时下发地址退回回环而不是空串`() {
        // 空串会让信令直接参数错误退出（relayOptions 要求 addr 与 port 同时有效），
        // 那样用户看到的是「启动失败」而不是「中继地址是回环」这行警告。
        val plan = fixture(host = "   ")
        assertPair(plan.signaling, "-relay-addr", "127.0.0.1")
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
