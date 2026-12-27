package com.nycdesk.app.net

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.IOException
import java.net.ConnectException
import java.net.NoRouteToHostException
import java.net.SocketTimeoutException
import java.net.UnknownHostException
import java.security.cert.CertificateException
import javax.net.ssl.SSLHandshakeException

/**
 * TLS 版本策略（NYCD-441）的纯决策判据：
 *   * 1.3 路径拒绝降级，1.2 路径只收 1.2；
 *   * 只有握手/IO 类失败才换 1.2 重试；身份类失败、超时、连接被拒都不重试。
 */
class TlsProtocolPolicyTest {

    @Test
    fun versionCheckRejectsDowngradeAndWrongLegacy() {
        assertTrue(TlsProtocolPolicy.verifyNegotiated(legacy = false, negotiated = "TLSv1.3"))
        assertFalse(
            "1.3 路径拒绝降级到 1.2",
            TlsProtocolPolicy.verifyNegotiated(legacy = false, negotiated = "TLSv1.2"),
        )
        assertTrue(TlsProtocolPolicy.verifyNegotiated(legacy = true, negotiated = "TLSv1.2"))
        assertFalse(
            "1.2 路径只收 1.2",
            TlsProtocolPolicy.verifyNegotiated(legacy = true, negotiated = "TLSv1.3"),
        )
        assertFalse("没有协商结果不算通过", TlsProtocolPolicy.verifyNegotiated(legacy = false, negotiated = null))
    }

    @Test
    fun retryClassificationIsWhitelist() {
        assertTrue(
            "对端只支持 1.2 时握手失败要重试",
            TlsProtocolPolicy.shouldRetryWithTls12(SSLHandshakeException("Received fatal alert: protocol_version")),
        )
        assertTrue(
            "本机没有 TLSv1.3 时 1.3 路径要回退 1.2",
            TlsProtocolPolicy.shouldRetryWithTls12(TlsProtocolPolicy.TlsProtocolUnavailableException("TLSv1.3")),
        )
        assertFalse(
            "版本复核失败（降级）不重试",
            TlsProtocolPolicy.shouldRetryWithTls12(
                TlsProtocolPolicy.TlsVersionMismatchException("TLSv1.3", "TLSv1.2"),
            ),
        )
        assertFalse(
            "超时不重试",
            TlsProtocolPolicy.shouldRetryWithTls12(SocketTimeoutException("read timed out")),
        )
        assertFalse(
            "pin 不符不重试",
            TlsProtocolPolicy.shouldRetryWithTls12(
                SSLHandshakeException("handshake failed")
                    .apply { initCause(CertificateException("TLS_PIN_MISMATCH: x")) },
            ),
        )
        assertFalse(
            "缺链不重试",
            TlsProtocolPolicy.shouldRetryWithTls12(CertificateException("TLS_CHAIN_INCOMPLETE: 只发了叶子")),
        )
        assertFalse(
            "身份变化不重试",
            TlsProtocolPolicy.shouldRetryWithTls12(
                TlsIdentityChangedException("127.0.0.1:7812", "a".repeat(64), "b".repeat(64)),
            ),
        )
        assertFalse(
            "连接被拒（TCP 层）不重试",
            TlsProtocolPolicy.shouldRetryWithTls12(ConnectException("Connection refused")),
        )
        assertFalse(
            "外层是 IOException、内层是连接被拒：整条 cause 链都要扫到，不重试",
            TlsProtocolPolicy.shouldRetryWithTls12(IOException("outer", ConnectException("Connection refused"))),
        )
        assertFalse(
            "外层是 SSLHandshakeException、内层是路由不通：不重试",
            TlsProtocolPolicy.shouldRetryWithTls12(
                SSLHandshakeException("outer").apply { initCause(NoRouteToHostException("no route")) },
            ),
        )
        assertFalse(
            "外层是 IOException、内层是解析失败：不重试",
            TlsProtocolPolicy.shouldRetryWithTls12(IOException("outer", UnknownHostException("no such host"))),
        )
        assertTrue(
            "外层是 IOException、内层是握手失败：仍按握手失败重试",
            TlsProtocolPolicy.shouldRetryWithTls12(
                IOException("outer").apply { initCause(SSLHandshakeException("inner")) },
            ),
        )
    }
}
