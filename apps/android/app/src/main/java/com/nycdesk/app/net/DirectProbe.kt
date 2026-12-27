package com.nycdesk.app.net

import java.io.IOException
import java.net.InetSocketAddress
import java.net.Socket
import java.security.GeneralSecurityException
import java.security.cert.CertificateException
import javax.net.ssl.SSLContext
import javax.net.ssl.SSLSocket

/**
 * 只做一次 TLS 握手，回答「`host:port` 出示的是哪张证书」。
 *
 * 为什么需要探测这一步：直连的第一次连接必须先把指纹给用户看，再决定连不连
 * （[DirectPin] 的首次确认）。指纹只有在握手中才能看到，而**真会话不能用来取指纹** ——
 * 那时候配对码已经交给对方了，等于先信任再验身份。
 *
 * 这一跳**不校验 pin**（还没有 pin 可校），只校验有效期；信任判断在
 * [DirectLink.open] 里做（首见/一致/变了），并把指纹钉给随后的会话。所以它不发送
 * 任何会话帧、不发 SRP、不发配对码 —— 对端看到的只是"有人做了个 TLS 握手就断开"。
 *
 * pin 取的是**叶子证书**的 SPKI：与 [SessionClient] 建会话时
 * [TlsPin.pinOnlyTrustManagers] 比较的是同一个对象（链首）。取中间 CA 会让下一跳
 * 以 `TLS_PIN_MISMATCH` 失败 —— 那种失败看起来像"服务器换了证书"，其实是取错了对象。
 */
object DirectProbe {

    /**
     * 拨号预算（TCP connect）：局域网里一个 RTT 的量级，超了就说明对端根本没在监听。
     * 与「连上之后等 TLS」是两个概念 —— 后者等的是对端**回到 accept 循环**，那是几秒的事
     * （宿主重启时实测 6.05 s 的启动空白），拿 2 s 去量它必然误判成"没回应"。
     */
    const val DIAL_TIMEOUT_MS: Int = 2_000

    /**
     * 握手读预算：TCP 通了之后等对端把 TLS 记录读完/写完的时间。
     *
     * 推导：**必须 ≥ 会话语义里同一跳的预算** —— [SessionClient] 的握手读默认也是 6 s，
     * 而这两步等的是同一件事（宿主从"刚起来/刚收尾"回到等待状态）。取同一个数量级，
     * 免得同一个现场在「核实身份」超时 2 s、到「建立会话通道」又超时 6 s，把一次失败变两次。
     */
    const val HANDSHAKE_TIMEOUT_MS: Int = 6_000

    fun identity(
        host: String,
        port: Int,
        connectTimeoutMs: Int = DIAL_TIMEOUT_MS,
        handshakeTimeoutMs: Int = HANDSHAKE_TIMEOUT_MS,
    ): String {
        var lastError: Exception? = null
        // 先只开 TLS 1.3；对端只支持 1.2（Win10 1809 宿主）时换一条新 TCP 用 1.2 重试一次。
        // 身份类失败与超时不重试（见 TlsProtocolPolicy）。
        for (legacy in listOf(false, true)) {
            try {
                return probeOnce(host, port, connectTimeoutMs, handshakeTimeoutMs, legacy)
            } catch (e: IOException) {
                lastError = e
                if (legacy || !TlsProtocolPolicy.shouldRetryWithTls12(e)) throw e
            } catch (e: GeneralSecurityException) {
                lastError = e
                if (legacy || !TlsProtocolPolicy.shouldRetryWithTls12(e)) throw e
            }
        }
        throw lastError ?: IOException("TLS 握手失败")
    }

    private fun probeOnce(
        host: String,
        port: Int,
        connectTimeoutMs: Int,
        handshakeTimeoutMs: Int,
        legacy: Boolean,
    ): String {
        val pin = arrayOfNulls<String>(1)
        // 放行握手、记下叶子 pin、校验有效期：三件事都在 TlsPin 里（与 pin/tofu 两个 Manager 同一份）。
        val context = SSLContext.getInstance("TLS").apply {
            init(null, arrayOf(TlsPin.captureLeafPinTrustManager { captured -> pin[0] = captured }), null)
        }
        val raw = Socket()
        try {
            raw.connect(InetSocketAddress(host, port), connectTimeoutMs)
            raw.soTimeout = handshakeTimeoutMs
            val ssl = context.socketFactory.createSocket(raw, host, port, true) as SSLSocket
            try {
                TlsProtocolPolicy.applyProtocols(ssl, legacy)
                ssl.startHandshake()
                val negotiated = ssl.session.protocol
                if (!TlsProtocolPolicy.verifyNegotiated(legacy, negotiated)) {
                    throw TlsProtocolPolicy.TlsVersionMismatchException(
                        TlsProtocolPolicy.expectedProtocol(legacy),
                        negotiated,
                    )
                }
                return pin[0]
                    ?: throw CertificateException("TLS_CHAIN_INCOMPLETE: 握手成功但没取到证书")
            } finally {
                runCatching { ssl.close() }
            }
        } finally {
            runCatching { raw.close() }
        }
    }
}
