package com.nycdesk.app.net

import java.io.BufferedReader
import java.io.BufferedWriter
import java.io.Closeable
import java.io.EOFException
import java.io.IOException
import java.io.InputStreamReader
import java.io.OutputStreamWriter
import java.net.InetSocketAddress
import java.net.Socket
import java.nio.charset.StandardCharsets
import javax.net.ssl.SSLContext
import javax.net.ssl.SSLSocket
import javax.net.ssl.TrustManager

/**
 * 一条 **TCP → TLS → NDJSON（一行一条）** 连接的全部 IO。
 *
 * 为什么抽出来：信令服务器在两个角色下是同一个传输 —— 主控端走 `lookup/connect`（[SignalingClient]），
 * 被控端走 `register/ping`（[HostRegistration]）。两边各自建一次 socket、各自设一次 TLS 1.3、
 * 各自包一层 BufferedReader，曾经是 73 个 token 的逐字重复；更贵的是**两边会各自慢慢漂移**
 * （一边改了超时/协议列表，另一边没改），而漂移的表现是"只有被控端/只有主控端连不上"。
 *
 * 行为边界（照搬原实现，一个字没改）：
 *   - 先 TCP 连接（带 [timeoutMs]），再包成 TLS，握手后记录协商版本与对端身份 pin；
 *   - 失败时把 JSSE 包在 `SSLHandshakeException` 里的 [java.security.cert.CertificateException]
 *     剥出来（[unwrapTlsCause]），否则调用方只能看到一句 "Received fatal alert"；
 *   - 读写都按行；空行跳过（服务端心跳/日志不会插空行，但读到就跳过更稳）。
 *
 * 信任判定不在这里：`trustManagers` 由调用方按自己的口径算好（信令是 manifest/TOFU，注册是列表里的 pin）。
 */
internal class TlsWire(
    private val host: String,
    private val port: Int,
    private val trustManagers: Array<TrustManager>,
    private val timeoutMs: Int,
) : Closeable {

    private var socket: SSLSocket? = null
    private var raw: Socket? = null
    private var reader: BufferedReader? = null
    private var writer: BufferedWriter? = null

    /** 实际协商到的 TLS 版本（如 TLSv1.3），仅握手成功后非空。 */
    var tlsVersion: String? = null
        private set

    /** 握手时看到的对端身份 pin（链上有 CA 就是 CA，自签就是叶子，见 [TlsPin.identityOf]）。 */
    var verifiedPin: String? = null
        private set

    /** 建连 + 握手；任一步失败抛 IOException / CertificateException（原因已剥出）。 */
    fun connect() {
        close()
        val context = SSLContext.getInstance("TLS").apply { init(null, trustManagers, null) }
        val plain = Socket()
        raw = plain
        try {
            plain.connect(InetSocketAddress(host, port), timeoutMs)
        } catch (e: Exception) {
            close()
            throw e
        }
        plain.soTimeout = timeoutMs
        val ssl = context.socketFactory.createSocket(plain, host, port, true) as SSLSocket
        try {
            // 服务端最低 TLS 1.3；显式优先 1.3，老设备不支持时保留默认集合（由服务端拒绝低版本）。
            try {
                ssl.enabledProtocols = arrayOf("TLSv1.3", "TLSv1.2")
            } catch (_: IllegalArgumentException) {
                // 该设备协议列表不含 TLSv1.3 字面量
            }
            ssl.startHandshake()
            tlsVersion = ssl.session.protocol
            verifiedPin = TlsPin.identityPinOf(ssl.session.peerCertificates)
            socket = ssl
            raw = null
            reader = BufferedReader(InputStreamReader(ssl.inputStream, StandardCharsets.UTF_8))
            writer = BufferedWriter(OutputStreamWriter(ssl.outputStream, StandardCharsets.UTF_8))
        } catch (e: Exception) {
            runCatching { ssl.close() }
            throw unwrapTlsCause(e)
        }
    }

    /** 写一行并 flush（NDJSON 一拍一条，不攒）。 */
    fun sendLine(line: String) {
        val target = writer ?: throw IOException("信令未连接")
        target.write(line)
        target.newLine()
        target.flush()
    }

    /** 读下一条非空行；连接被对端关闭时抛 [EOFException]。 */
    fun readLine(): String {
        val source = reader ?: throw IOException("信令未连接")
        while (true) {
            val line = source.readLine() ?: throw EOFException("信令连接被服务端关闭")
            if (line.isNotBlank()) return line
        }
    }

    /** 本端 TCP 地址（主机部分），用于 lookup 的 `requester_addr`；未连接时为空串。 */
    fun localAddress(): String =
        socket?.localSocketAddress?.toString()?.substringBefore(':') ?: ""

    override fun close() {
        runCatching { socket?.close() }
        // 还在 TCP 建连/握手阶段的 socket 也要关：调用方 stop() 时可能正阻塞在 connect 上。
        runCatching { raw?.close() }
        socket = null
        raw = null
        reader = null
        writer = null
    }
}
