package com.nycdesk.app.net

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import java.io.ByteArrayInputStream
import java.security.cert.CertificateException
import java.security.cert.CertificateFactory
import java.security.cert.X509Certificate
import javax.net.ssl.X509TrustManager
import org.junit.Test

/**
 * P2P 心跳保活单测：空帧格式 + 心跳线程生命周期。
 * 帧写字节的正确性由真机长空闲验收覆盖（9s 阈值内不断链）。
 */
class SessionClientHeartbeatTest {

    @Test
    fun heartbeatFrame_isExactlyFourZeroBytes() {
        // host 把 0 长度帧当心跳（不下交、只刷新链路存活），必须是恰好 4 字节 [0,0,0,0]
        val frame = Framing.appendFrame(ByteArray(0))
        assertEquals(4, frame.size)
        assertArrayEquals(byteArrayOf(0, 0, 0, 0), frame)
        assertEquals(0L, Framing.readLength(frame))
    }

    @Test
    fun heartbeatFrame_parsesAsEmptyFrameNotConfusedWithJson() {
        val reader = FrameReader()
        val frames = reader.feed(Framing.appendFrame(ByteArray(0)))
        assertEquals(1, frames.size)
        assertEquals(0, frames[0].size)
        // 真实 JSON 至少 "{}" 两字节，0 长度不会与任何控制消息混淆
        assertTrue(frames[0].isEmpty())
    }

    @Test
    fun p2pTrustManager_rejectsMissingChain() {
        // 会话通道的信任模型是"仅 pin"：宁可拒绝，也不能在没有证书时静默放行。
        // 任意 64 位 hex 都行：这条断言的是"没有证书链时不许放行"，与具体 pin 值无关。
        val tm = TlsPin.pinOnlyTrustManagers("1".repeat(64)).first() as X509TrustManager
        try {
            tm.checkServerTrusted(null, "ECDHE_ECDSA")
            throw AssertionError("缺证书链必须抛 CertificateException")
        } catch (e: CertificateException) {
            assertTrue(e.message!!.contains("未提供证书链"))
        }
    }

    // ---------------------------------------------------------------------
    // 钉中间 CA（D-053）：从对端出示的链里挑签发者，而不是链首的叶子。
    //
    // 夹具是两张**一次性生成后烤死在这里**的证书（仅测试数据，私钥未入库）：
    // 叶子由 TEST_CA 签发。它们不是 devcert 资产——测试要证明的是"挑选与比对逻辑"，
    // 与现役部署的 pin 值无关。
    // ---------------------------------------------------------------------

    private fun cert(derBase64: String): X509Certificate =
        CertificateFactory.getInstance("X.509")
            // 用 JDK 的 Base64 而不是 android.util.Base64：单测跑在 JVM 上，
            // Android 桩实现的方法会返回默认值（null），NPE 会伪装成"证书解析失败"。
            .generateCertificate(ByteArrayInputStream(java.util.Base64.getMimeDecoder().decode(derBase64))) as X509Certificate

    @Test
    fun issuerSelection_pinsIntermediateNotLeaf() {
        val ca = cert(TEST_CA_DER_BASE64)
        val leaf = cert(TEST_LEAF_DER_BASE64)
        val issuer = TlsPin.issuerOf(arrayOf(leaf, ca))
        assertEquals("应当挑出签发叶子的中间 CA", ca.subjectDN, issuer.subjectDN)
        // 传输/展示用的 pin 必须是 CA 的，不是叶子的：两者相等说明取错了对象。
        assertEquals(TlsPin.spkiPin(ca.publicKey.encoded), TlsPin.issuerPinOf(arrayOf(leaf, ca)))
        assertNotEquals(TlsPin.spkiPin(leaf.publicKey.encoded), TlsPin.issuerPinOf(arrayOf(leaf, ca)))
        // 与 spkiPin 独立算出的期望值交叉核对（夹具的 CA 公钥指纹）。
        assertEquals(TEST_CA_PIN_HEX, TlsPin.issuerPinOf(arrayOf(leaf, ca)))
    }

    @Test
    fun issuerSelection_rejectsLeafOnlyChain() {
        val leaf = cert(TEST_LEAF_DER_BASE64)
        try {
            TlsPin.issuerOf(arrayOf(leaf))
            throw AssertionError("只发了叶子必须抛 CertificateException")
        } catch (e: CertificateException) {
            assertTrue("错误文案必须点名链不完整：${e.message}", e.message!!.contains("TLS_CHAIN_INCOMPLETE"))
            assertFalse("链不完整不能被报成 pin 不匹配", e.message!!.contains("TLS_PIN_MISMATCH"))
        }
        assertNull(TlsPin.issuerPinOf(arrayOf(leaf)))
        assertNull(TlsPin.issuerPinOf(null))
    }

    @Test
    fun issuerSelection_rejectsChainWithoutIssuer() {
        // 链够长但没有任何一张签出了叶子的签名（真实的 cert.pem 拼错形态）：
        // 仍然是"链不完整"，不能因为"链够长"就放过，更不能退化成比叶子。
        val leaf = cert(TEST_LEAF_DER_BASE64)
        val anotherLeaf = cert(TEST_LEAF_DER_BASE64)
        try {
            TlsPin.issuerOf(arrayOf(leaf, anotherLeaf))
            throw AssertionError("链上没有签发者必须抛 CertificateException")
        } catch (e: CertificateException) {
            assertTrue(e.message!!.contains("TLS_CHAIN_INCOMPLETE"))
        }
    }

    @Test
    fun p2pSessionClient_startsWithoutTlsMetadataBeforeConnect() {
        // 未连接时不能预先谎报"已加密"：界面读的就是这两个字段。
        val client = SessionClient("127.0.0.1", 1, pinHex = TEST_CA_PIN_HEX)
        assertNull(client.negotiatedProtocol)
        assertNull(client.verifiedPin)
        client.close()
    }

    @Test
    fun startHeartbeat_createsNamedDaemonThread() {
        val client = SessionClient("127.0.0.1", 1)
        // 不 connect：output 为 null 时心跳写会抛异常并静默退出，不影响线程创建/命名断言
        client.startHeartbeat(intervalMs = 50)
        val thread = client.heartbeatThreadRef
        assertNotNull(thread)
        assertEquals("nycdesk-p2p-heartbeat", thread!!.name)
        assertTrue(thread.isDaemon)
        client.close()
    }

    @Test
    fun startHeartbeat_isIdempotent() {
        val client = SessionClient("127.0.0.1", 1)
        client.startHeartbeat(intervalMs = 50)
        val first = client.heartbeatThreadRef
        client.startHeartbeat(intervalMs = 50)
        assertEquals(first, client.heartbeatThreadRef)
        client.close()
    }

    @Test
    fun close_stopsAndClearsHeartbeatThread() {
        val client = SessionClient("127.0.0.1", 1)
        client.startHeartbeat(intervalMs = 50)
        assertNotNull(client.heartbeatThreadRef)
        client.close()
        assertNull(client.heartbeatThreadRef)
    }
}

// 测试夹具：一次性生成的 CA + 由它签发的叶子（P-256，仅测试数据，私钥未入库）。
private const val TEST_CA_DER_BASE64 =
    "MIIBxzCCAW2gAwIBAgIUfoGRMe361OtB5GLrggGRjUOAGOcwCgYIKoZIzj0EAwIwMTEVMBMGA1UECgwMTllDRGVzayBUZXN0MRgwFgYDVQQDDA9OWUNEZXNrIFRlc3QgQ0EwHhcNMjYxMTI2MTYzNzMyWhcNMzYxMTIzMTYzNzMyWjAxMRUwEwYDVQQKDAxOWUNEZXNrIFRlc3QxGDAWBgNVBAMMD05ZQ0Rlc2sgVGVzdCBDQTBZMBMGByqGSM49AgEGCCqGSM49AwEHA0IABBQ6+MS/cGemXQg3RMnRfnVRwqwhUAQnYJ709zU7qMC0UlXNcmYApqX3QrX6fkE9hgHob9FSs4DOQOYy8CnUXNajYzBhMB0GA1UdDgQWBBTUfQMVNy6E8ucMY1nr4ZSrJDCCRTAfBgNVHSMEGDAWgBTUfQMVNy6E8ucMY1nr4ZSrJDCCRTAPBgNVHRMBAf8EBTADAQH/MA4GA1UdDwEB/wQEAwIBBjAKBggqhkjOPQQDAgNIADBFAiBKGe4pOUE0Uzd7jWz0K73L4msfXlw7i3YEBX/FCgNIvgIhAKfAdR00xraTblsD/PdoPQOR7MfFAWCrKZDTT+8216uY"

private const val TEST_LEAF_DER_BASE64 =
    "MIIB8TCCAZegAwIBAgIUbun7T2KOScZy+nB4osTJbSF1ZtAwCgYIKoZIzj0EAwIwMTEVMBMGA1UECgwMTllDRGVzayBUZXN0MRgwFgYDVQQDDA9OWUNEZXNrIFRlc3QgQ0EwHhcNMjYxMTI2MTYzNzMyWhcNMjcxMTI2MTYzNzMyWjArMRUwEwYDVQQKDAxOWUNEZXNrIFRlc3QxEjAQBgNVBAMMCTEyNy4wLjAuMTBZMBMGByqGSM49AgEGCCqGSM49AwEHA0IABMeKeSYnJzuHHJCtdzyJ/Wxj6MmcesRfLXwEwAxt8iL98eVB8eUktPUE/viJF/bXAFZfgfEF2qKX+i+Qj9QHqnCjgZIwgY8wGgYDVR0RBBMwEYcEfwAAAYIJbG9jYWxob3N0MAwGA1UdEwEB/wQCMAAwDgYDVR0PAQH/BAQDAgeAMBMGA1UdJQQMMAoGCCsGAQUFBwMBMB0GA1UdDgQWBBTDZzxMkBhQBBtMpFGKI8zucEbfjTAfBgNVHSMEGDAWgBTUfQMVNy6E8ucMY1nr4ZSrJDCCRTAKBggqhkjOPQQDAgNIADBFAiEAjWw2PZ6hFvMdgRyQAU8TFHgj633F0NczzpqDBpyQSeoCIBR6iMu8Pf21cy3HJEQYuDpcansSP6kpllG9F77pEJ1/"

private const val TEST_CA_PIN_HEX = "c67353a87785f3fa96e9efec1a8b67766db4b1fb6d575feccfeacef03de1632d"
