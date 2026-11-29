package com.nycdesk.app.net

import java.io.File
import javax.net.ssl.SSLContext
import javax.net.ssl.SSLSocket
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 8443 分流靠 ALPN 认「这是会话还是信令」，而这两条连接在代码里长得几乎一样。
 *
 * 所以这里钉三件事：会话 socket 确实带上了 `nycdesk/session`；一条没动过的 socket 上面是空的；
 * `SignalingClient` 的源码里不许出现任何 ALPN 设置（信令一旦被分流到隧道后端，握手在对面
 * 直接失败，而用户看到的只是「连不上」——查起来会花掉一整晚）。
 */
class SessionAlpnTest {

    private fun plainSocket(): SSLSocket =
        (SSLContext.getInstance("TLSv1.3").apply { init(null, null, null) }
            .socketFactory.createSocket() as SSLSocket)

    @Test
    fun sessionSocketCarriesTheTunnelAlpn() {
        val ssl = plainSocket()
        try {
            SessionClient.applySessionAlpn(ssl)
            assertEquals(
                listOf(SessionClient.ALPN_SESSION),
                ssl.sslParameters.applicationProtocols?.toList(),
            )
        } finally {
            ssl.close()
        }
    }

    @Test
    fun anUntouchedSocketHasNoAlpn() {
        val ssl = plainSocket()
        try {
            assertTrue(
                "没有打过 SessionClient.applySessionAlpn 的 socket 上不该有 ALPN",
                ssl.sslParameters.applicationProtocols.isNullOrEmpty(),
            )
        } finally {
            ssl.close()
        }
    }

    @Test
    fun signalingSourceNeverSetsAlpn() {
        val source = File("src/main/java/com/nycdesk/app/net/SignalingClient.kt")
        assertTrue("找不到信令客户端源码：${source.absolutePath}", source.isFile)
        val text = source.readText()
        for (needle in listOf("applicationProtocols", "ALPN", "alpnProtocols")) {
            assertTrue(
                "SignalingClient 里出现了 `$needle`：信令带 ALPN 会被 8443 分到隧道后端",
                !text.contains(needle),
            )
        }
    }
}
