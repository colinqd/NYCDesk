package com.nycdesk.app.net

import java.net.InetSocketAddress
import java.net.Socket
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

    fun identity(host: String, port: Int, timeoutMs: Int = 6_000): String {
        val pin = arrayOfNulls<String>(1)
        // 放行握手、记下叶子 pin、校验有效期：三件事都在 TlsPin 里（与 pin/tofu 两个 Manager 同一份）。
        val context = SSLContext.getInstance("TLS").apply {
            init(null, arrayOf(TlsPin.captureLeafPinTrustManager { captured -> pin[0] = captured }), null)
        }
        val raw = Socket()
        try {
            raw.connect(InetSocketAddress(host, port), timeoutMs)
            raw.soTimeout = timeoutMs
            val ssl = context.socketFactory.createSocket(raw, host, port, true) as SSLSocket
            try {
                // 与被控端同一口径：只谈 TLS 1.3。开 1.2 只会让"降级成功"变成一个没人处理的状态。
                ssl.enabledProtocols = arrayOf("TLSv1.3")
                ssl.startHandshake()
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
