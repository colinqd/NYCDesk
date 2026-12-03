package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import java.security.cert.CertificateException

/**
 * 信令这一跳在 TOFU 下的端到端行为：真 TLS 握手、真证书、真指纹。
 *
 * 覆盖方案 §P0 的四条判据里属于网络层的三条：
 *   - 首次连接：空 pin 不再报「证书与配置里的 pin 不一致」，记下身份就连上；
 *   - 身份变化：报身份变了（带新旧指纹），**不阻断**——用户点继续就能连；
 *   - 显式 pin：填错了拒绝（且文案里服务器给的值与你配置的值都在），填对了连上。
 *
 * 钉的是签发 CA 而不是叶子：同一 CA 换叶子对客户端零动作，这是 D-053 定的口径，
 * 也是"自建服务器续期不用重新配"的前提。
 */
class SignalingTofuTest {

    private val caPin get() = TlsPin.spkiPin(TlsTestServer.certificate("ca.pem").publicKey.encoded)
    private val selfSignedPin get() = TlsPin.spkiPin(TlsTestServer.certificate("selfsigned.pem").publicKey.encoded)
    private val leafAPin get() = TlsPin.spkiPin(TlsTestServer.certificate("leaf_a.pem").publicKey.encoded)

    /** 模拟 Activity 里那份 TOFU 记录：握手验过之后把 pin 记下来，下次连接带着它。 */
    private class TofuMemory(private val addr: String) {
        var known: String? = null
        var accepts = 0

        fun trust() = SignalingTrust.Tofu(addr, known) { pin ->
            known = pin
            accepts += 1
        }
    }

    private fun connect(server: TlsTestServer, trust: SignalingTrust): SignalingClient =
        SignalingClient("127.0.0.1", server.port, trust).also { it.connect() }

    @Test
    fun firstUse_acceptsSelfSignedServerAndRecordsLeafIdentity() {
        // 自建服务器最常见的形态：一张自签 pem（方案 §P3）。没有 CA 可钉时身份就是叶子本身。
        TlsTestServer("selfsigned.pem", "selfsigned.key").use { server ->
            val memory = TofuMemory("127.0.0.1:${server.port}")
            val client = connect(server, memory.trust())
            assertEquals(selfSignedPin, memory.known)
            assertEquals("握手成功后展示的身份要与记录一致", selfSignedPin, client.verifiedPin)
            assertEquals("TLSv1.3", client.negotiatedProtocol)
            client.close()
        }
    }

    @Test
    fun firstUse_withChain_recordsTheIssuingCaNotTheLeaf() {
        TlsTestServer("leaf_a.pem", "leaf_a.key", chainResources = listOf("ca.pem")).use { server ->
            val memory = TofuMemory("127.0.0.1:${server.port}")
            connect(server, memory.trust()).close()
            assertEquals("钉的必须是签发 CA", caPin, memory.known)
            assertNotEquals("钉叶子的实现会在这里露馅", leafAPin, memory.known)
        }
    }

    @Test
    fun sameIdentity_matchesAndKeepsTheRecord() {
        TlsTestServer("leaf_a.pem", "leaf_a.key", chainResources = listOf("ca.pem")).use { server ->
            val memory = TofuMemory("127.0.0.1:${server.port}")
            connect(server, memory.trust()).close()
            connect(server, memory.trust()).close()
            assertEquals("两次握手都验过就记两次，值不变", caPin, memory.known)
        }
    }

    @Test
    fun identityChange_isReportedWithBothPrefixes() {
        TlsTestServer("selfsigned.pem", "selfsigned.key").use { server ->
            // 记录里是「上次见到的那张证书」的 pin：这就是用户换证书之后本机看到的样子。
            val memory = TofuMemory("127.0.0.1:${server.port}")
            memory.known = leafAPin
            try {
                connect(server, memory.trust()).close()
                throw AssertionError("身份变了必须抛 TlsIdentityChangedException")
            } catch (e: TlsIdentityChangedException) {
                assertEquals("旧身份来自记录", leafAPin, e.knownPin)
                assertEquals("新身份来自这次出示的证书", selfSignedPin, e.presentedPin)
                assertTrue("提示里要有新旧两个 8 位前缀：${e.message}", e.message!!.contains(TofuStore.prefix(leafAPin)))
                assertTrue(e.message!!.contains(TofuStore.prefix(selfSignedPin)))
            }
            assertEquals("拒绝时不许偷偷改记录", leafAPin, memory.known)
        }
    }

    @Test
    fun identityChange_continuesAfterUserAccepts() {
        TlsTestServer("selfsigned.pem", "selfsigned.key").use { server ->
            val memory = TofuMemory("127.0.0.1:${server.port}")
            memory.known = leafAPin
            try {
                connect(server, memory.trust()).close()
                throw AssertionError("先要报身份变了")
            } catch (_: TlsIdentityChangedException) {
                // 用户点了「继续」：界面把这次的身份写进记录，再连一次。
                memory.known = selfSignedPin
            }
            connect(server, memory.trust()).close()
            assertEquals(selfSignedPin, memory.known)
        }
    }

    @Test
    fun explicitPin_mismatchIsRejectedWithBothValues() {
        TlsTestServer("leaf_a.pem", "leaf_a.key", chainResources = listOf("ca.pem")).use { server ->
            try {
                connect(server, SignalingTrust.Pinned(listOf(leafAPin))).close()
                throw AssertionError("显式 pin 填错必须拒绝")
            } catch (e: TlsPinMismatchException) {
                assertTrue("文案必须并排列出两边：${e.message}", e.message!!.contains("服务器给的是"))
                assertTrue(e.message!!.contains("你配置的是"))
                assertTrue(e.message!!.contains(TofuStore.prefix(caPin, TlsPinMismatchException.PREFIX_DIGITS)))
                assertTrue(e.message!!.contains(TofuStore.prefix(leafAPin, TlsPinMismatchException.PREFIX_DIGITS)))
            }
        }
    }

    @Test
    fun explicitPin_matchConnects() {
        TlsTestServer("leaf_a.pem", "leaf_a.key", chainResources = listOf("ca.pem")).use { server ->
            val client = connect(server, SignalingTrust.Pinned(listOf(caPin)))
            assertEquals(caPin, client.verifiedPin)
            client.close()
        }
    }

    @Test
    fun leafWithoutItsIssuer_isChainIncompleteNotIdentityChange() {
        // 漏发了签发 CA：这是部署错，不是「服务器换人了」。两者的处置完全不同，
        // 所以它不能退化成「接受叶子」（那会把缺链洗成接受），也不能报成身份变化。
        TlsTestServer("leaf_a.pem", "leaf_a.key").use { server ->
            val memory = TofuMemory("127.0.0.1:${server.port}")
            try {
                connect(server, memory.trust()).close()
                throw AssertionError("只发叶子的 CA 签发证书必须拒绝")
            } catch (e: CertificateException) {
                assertTrue("必须点名链不完整：${e.message}", e.message!!.contains("TLS_CHAIN_INCOMPLETE"))
                assertTrue(e !is TlsIdentityChangedException)
                assertTrue("链不完整不能被记成一次首次信任", memory.known == null)
            }
        }
    }
}
