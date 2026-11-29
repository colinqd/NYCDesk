package com.nycdesk.app.net

import java.io.File
import javax.net.ssl.SNIHostName
import javax.net.ssl.SSLContext
import javax.net.ssl.SSLSocket
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 8443 分流靠 ClientHello 里的 ALPN / SNI 认「这是会话还是信令」，而这两条连接在代码里几乎一样，
 * 且设参数这件事**可能只写不发**（真机上实测过 `alpn=[]`）。所以这里钉四件事：
 *
 *   1. 会话 socket 打上 ALPN 与 SNI 之后，两者都能从 `sslParameters` **读回来**；
 *   2. 没打过的 socket 上面是空的（证明不是环境自带的默认值）；
 *   3. 还没握手时「协商到的 ALPN」必须是 null——不许把「设了」当成「协商到了」；
 *   4. `SignalingClient` 源码里不许出现任何 ALPN/SNI 设置（信令一旦被分流到隧道后端，
 *      握手在对面直接失败，而用户看到的只是「连不上」）。
 */
class SessionAlpnTest {

    private fun plainSocket(): SSLSocket =
        (SSLContext.getInstance("TLSv1.3").apply { init(null, null, null) }
            .socketFactory.createSocket() as SSLSocket)

    @Test
    fun sessionSocketCarriesTheTunnelAlpn() {
        val ssl = plainSocket()
        try {
            SessionClient.applySessionRoute(ssl)
            assertEquals(
                listOf(SessionClient.ALPN_SESSION),
                ssl.sslParameters.applicationProtocols?.toList(),
            )
        } finally {
            ssl.close()
        }
    }

    @Test
    fun sessionSocketCarriesTheTunnelSni() {
        val ssl = plainSocket()
        try {
            SessionClient.applySessionRoute(ssl)
            val names = ssl.sslParameters.serverNames.orEmpty().map { it.toString() }
            assertTrue(
                "SNI 没设上，8443 就只能靠 ALPN 分流（而 ALPN 在 API<29 上不发送）：$names",
                names.any { it.contains(SessionClient.SNI_TUNNEL_HOST) },
            )
            assertTrue(
                "SNI 必须是 SNIHostName（裸字符串不会被写进 ClientHello）",
                ssl.sslParameters.serverNames.orEmpty()
                    .any { it is SNIHostName && it.asciiName == SessionClient.SNI_TUNNEL_HOST },
            )
        } finally {
            ssl.close()
        }
    }

    @Test
    fun anUntouchedSocketHasNeitherAlpnNorSni() {
        val ssl = plainSocket()
        try {
            assertTrue(
                "没有打过 SessionClient.applySessionRoute 的 socket 上不该有 ALPN",
                ssl.sslParameters.applicationProtocols.isNullOrEmpty(),
            )
            assertTrue(
                "没有打过 SessionClient.applySessionRoute 的 socket 上不该有 SNI",
                ssl.sslParameters.serverNames.isNullOrEmpty(),
            )
        } finally {
            ssl.close()
        }
    }

    @Test
    fun negotiatedAlpnIsNullBeforeHandshake() {
        val ssl = plainSocket()
        try {
            SessionClient.applySessionRoute(ssl)
            // 「设了」不等于「协商到了」：没有握手就没有协商结果，界面必须按「未分流」显示。
            assertNull(SessionClient.negotiatedAlpnOf(ssl))
        } finally {
            ssl.close()
        }
    }

    @Test
    fun signalingSourceNeverSetsAlpnOrSni() {
        val source = File("src/main/java/com/nycdesk/app/net/SignalingClient.kt")
        assertTrue("找不到信令客户端源码：${source.absolutePath}", source.isFile)
        val text = source.readText()
        for (needle in listOf(
            "applicationProtocols",
            "alpnProtocols",
            "ALPN",
            "serverNames",
            "SNIHostName",
            "nycdesk-tunnel",
        )) {
            assertTrue(
                "SignalingClient 里出现了 `$needle`：信令被 8443 分到隧道后端会直接握手失败",
                !text.contains(needle),
            )
        }
    }
}
