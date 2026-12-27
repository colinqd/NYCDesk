package com.nycdesk.app.net

import java.io.IOException
import java.net.ConnectException
import java.net.NoRouteToHostException
import java.net.SocketTimeoutException
import java.net.UnknownHostException
import java.security.cert.CertificateException
import javax.net.ssl.SSLException
import javax.net.ssl.SSLHandshakeException
import javax.net.ssl.SSLSocket

/**
 * TLS 版本策略（NYCD-441，对齐桌面端 #217）：**首选 TLS 1.3，失败回退 TLS 1.2 一次**。
 *
 * 为什么需要回退：Win10 1809 宿主的 Schannel 只有 TLS 1.2（桌面端 #217 已按同一口径修过），
 * 而 Android 主控此前把 `enabledProtocols` 钉成 TLSv1.3，连不上那台宿主。
 *
 * 三条边界：
 *   1. 1.3 路径只开 1.3，**拒绝降级**；1.2 路径只开 1.2、只收 1.2。协商后再复核一次版本。
 *   2. 只有「握手没谈成」这一类失败才换一条新 TCP 用 1.2 重试一次；身份/证书类失败
 *      （pin 不符、缺链、过期、身份变化）与超时**不重试** —— 重试只会把安全错误洗成超时
 *      （NYCD-34），或让用户多等一个预算。
 *   3. 两条路径共用同一个 TrustManager，pin 校验强度完全相同。
 */
object TlsProtocolPolicy {

    const val TLS_13 = "TLSv1.3"
    const val TLS_12 = "TLSv1.2"

    /** 协商到的版本与这条路径的预期不符（1.3 路径被降级，或 1.2 路径谈成了别的版本）。 */
    class TlsVersionMismatchException(val expected: String, val actual: String?) :
        SSLHandshakeException("TLS 版本复核失败：期望 $expected，实际 ${actual ?: "无"}")

    /** 本机协议栈不支持该协议（老 Android 没有 TLSv1.3）：1.3 路径据此回退 1.2。 */
    class TlsProtocolUnavailableException(val protocol: String) :
        SSLHandshakeException("本机不支持 $protocol")

    /** 这条路径唯一允许的协议：1.3 路径 = TLSv1.3，1.2 路径 = TLSv1.2。 */
    fun expectedProtocol(legacy: Boolean): String = if (legacy) TLS_12 else TLS_13

    /** 只开这一条路径的协议；本机不支持时抛 [TlsProtocolUnavailableException]（可回退 1.2）。 */
    fun applyProtocols(ssl: SSLSocket, legacy: Boolean) {
        val expected = expectedProtocol(legacy)
        if (expected !in ssl.supportedProtocols) {
            throw TlsProtocolUnavailableException(expected)
        }
        ssl.enabledProtocols = arrayOf(expected)
    }

    /** 协商后复核：1.3 路径拒绝降级，1.2 路径只收 1.2。 */
    fun verifyNegotiated(legacy: Boolean, negotiated: String?): Boolean =
        negotiated == expectedProtocol(legacy)

    /**
     * 这次握手失败值不值得换 TLS 1.2 重试。
     *
     * 白名单口径（NYCD-34）：先整条 cause 链排除身份/证书类失败与超时，再只放行
     * 「握手/IO 没谈成」这一类；连接被拒/路由不通/解析失败不重试（换 1.2 也一样）。
     */
    fun shouldRetryWithTls12(e: Throwable): Boolean {
        var node: Throwable? = e
        while (node != null) {
            when (node) {
                is TlsVersionMismatchException -> return false
                is CertificateException -> return false
                is SocketTimeoutException -> return false
                is LegDeadline.Expired -> return false
            }
            val message = node.message.orEmpty()
            if (SECURITY_MARKERS.any { message.contains(it) }) return false
            node = node.cause
        }
        node = e
        while (node != null) {
            when (node) {
                is ConnectException, is NoRouteToHostException, is UnknownHostException -> return false
            }
            node = node.cause
        }
        node = e
        while (node != null) {
            when (node) {
                is SSLException, is IOException -> return true
            }
            node = node.cause
        }
        return false
    }

    /** 与 [SessionPath] 同一组身份/策略标记：JSSE 会把 TrustManager 的异常包进握手异常。 */
    private val SECURITY_MARKERS = listOf(
        "TLS_PIN_MISMATCH",
        "TLS_IDENTITY_CHANGED",
        "TLS_CHAIN_INCOMPLETE",
        "TLS_CERT_EXPIRED",
        "TLS_CERT_NOT_YET_VALID",
    )
}
