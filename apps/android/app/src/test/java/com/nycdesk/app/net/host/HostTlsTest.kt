package com.nycdesk.app.net.host

import com.nycdesk.app.net.TlsPin
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Test
import java.net.InetSocketAddress
import java.net.ServerSocket
import java.net.Socket
import javax.net.ssl.SSLContext
import javax.net.ssl.SSLSocket

/**
 * Android 被控端（宿主模式）的 TLS 版本口径（NYCD-441）：
 * 同时接受 TLS 1.3（Android 10+ / Win11 主控）与 TLS 1.2（Win10 1809 主控）。
 *
 * 只验协议协商本身：客户端用不校 pin 的 TrustManager（身份校验由主控端 pin/SRP 负责，
 * 不在这一层），断言服务端真的把 1.2 与 1.3 都谈成了。
 */
class HostTlsTest {

    @Test
    fun `服务端同时接受 TLS12 与 TLS13 客户端`() {
        val server = HostTls.createServerSocket(HostTestCerts.ec, 0)
        val acceptThread = Thread({
            repeat(2) {
                val client = try {
                    server.accept() as SSLSocket
                } catch (_: Exception) {
                    return@Thread
                }
                try {
                    HostTls.handshake(client, 3_000)
                } catch (_: Exception) {
                    // 握手失败由客户端那条断言报出来。
                } finally {
                    runCatching { client.close() }
                }
            }
        }, "host-tls-test-accept").apply {
            isDaemon = true
            start()
        }
        try {
            val port = server.localPort
            assertEquals("Win10 主控（只开 1.2）必须能连上 Android 宿主", "TLSv1.2", handshakeWith(port, "TLSv1.2"))
            assertEquals("TLS 1.3 路径不许回归", "TLSv1.3", handshakeWith(port, "TLSv1.3"))
        } finally {
            runCatching { server.close() }
            acceptThread.join(1_000)
        }
    }

    @Test
    fun `端口被占用时给出一行最短可读原因`() {
        // NYCD-497：启动失败原因会显示在红灯旁，必须是系统错误的最短可读形式（不堆机制解释）。
        val occupied = ServerSocket(0)
        try {
            val port = occupied.localPort
            val error = runCatching { HostTls.createServerSocket(HostTestCerts.ec, port) }.exceptionOrNull()
            assertNotNull("端口被占用必须抛出可显示的 HostSessionException", error)
            assertEquals("端口 $port 已被占用", (error as HostSessionException).message)
        } finally {
            runCatching { occupied.close() }
        }
    }

    private fun handshakeWith(port: Int, protocol: String): String {
        val context = SSLContext.getInstance("TLS").apply {
            init(null, arrayOf(TlsPin.captureLeafPinTrustManager { }), null)
        }
        val raw = Socket()
        raw.connect(InetSocketAddress("127.0.0.1", port), 2_000)
        raw.soTimeout = 3_000
        val ssl = context.socketFactory.createSocket(raw, "127.0.0.1", port, true) as SSLSocket
        try {
            ssl.enabledProtocols = arrayOf(protocol)
            ssl.startHandshake()
            return ssl.session.protocol
        } finally {
            runCatching { ssl.close() }
        }
    }
}
