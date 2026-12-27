package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test
import java.io.Closeable
import java.net.InetAddress
import java.net.ServerSocket
import java.net.Socket
import java.net.SocketTimeoutException
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import javax.net.ssl.SSLSocket

/**
 * TLS 1.2 回退（NYCD-441，对齐桌面端 #217）：
 *
 * 首选 TLS 1.3；对端只支持 1.2（Win10 1809 宿主）时换一条新 TCP 用 1.2 重试一次。
 * 身份类失败（pin 不符/缺链/证书过期）与超时不重试；两条路径 pin 校验同等强度。
 *
 * 服务端是 [TlsTestServer] 的 `protocols = ["TLSv1.2"]` 形态 —— 真 TLS 握手、真证书夹具，
 * 只是把服务端协议集合钉成 1.2，模拟那台 Win10 1809 宿主。
 */
class Tls12FallbackTest {

    private val selfSignedPin: String
        get() = TlsPin.spkiPin(TlsTestServer.certificate("selfsigned.pem").publicKey.encoded)

    private fun tls12OnlyServer(
        afterHandshake: ((SSLSocket) -> Unit)? = null,
    ) = TlsTestServer(
        "selfsigned.pem",
        "selfsigned.key",
        afterHandshake = afterHandshake,
        protocols = arrayOf("TLSv1.2"),
    )

    @Test
    fun sessionClient_fallsBackToTls12WhenPeerOnlySupports12() {
        tls12OnlyServer().use { server ->
            val client = SessionClient(
                "127.0.0.1",
                server.port,
                timeoutMs = 3_000,
                pinHex = selfSignedPin,
            )
            try {
                client.connect()
                assertEquals("对端只支持 1.2 时必须回退并协商到 TLSv1.2", "TLSv1.2", client.negotiatedProtocol)
                assertEquals("1.2 路径的 pin 校验必须与 1.3 同等强度", selfSignedPin, client.verifiedPin)
                assertEquals("1.3 失败一次 + 1.2 重试一次 = 2 条连接", 2, server.acceptedConnections.get())
                assertEquals("只有 1.2 那次握手成功", 1, server.completedHandshakes.get())
            } finally {
                client.close()
            }
        }
    }

    @Test
    fun sessionClient_prefersTls13WhenPeerSupportsBoth() {
        TlsTestServer("selfsigned.pem", "selfsigned.key").use { server ->
            val client = SessionClient("127.0.0.1", server.port, timeoutMs = 3_000, pinHex = selfSignedPin)
            try {
                client.connect()
                assertEquals("TLSv1.3", client.negotiatedProtocol)
                assertEquals("1.3 一次成功，不许先试 1.2", 1, server.acceptedConnections.get())
            } finally {
                client.close()
            }
        }
    }

    @Test
    fun sessionClient_pinMismatchOnTls13Peer_isNotRetried() {
        TlsTestServer("selfsigned.pem", "selfsigned.key").use { server ->
            val client = SessionClient("127.0.0.1", server.port, timeoutMs = 3_000, pinHex = "0".repeat(64))
            try {
                client.connect()
                fail("错 pin 必须握不上")
            } catch (e: Exception) {
                assertTrue("错 pin 要报 TLS_PIN_MISMATCH：$e", isPinMismatch(e))
                assertEquals("身份类失败不许再换 1.2 重试", 1, server.acceptedConnections.get())
            } finally {
                client.close()
            }
        }
    }

    @Test
    fun sessionClient_pinMismatchOnTls12Peer_isReportedNotMasked() {
        tls12OnlyServer().use { server ->
            val client = SessionClient("127.0.0.1", server.port, timeoutMs = 3_000, pinHex = "0".repeat(64))
            try {
                client.connect()
                fail("错 pin 必须握不上")
            } catch (e: Exception) {
                assertTrue("1.2 路径的错 pin 也要报 TLS_PIN_MISMATCH：$e", isPinMismatch(e))
                assertEquals("1.3 失败 + 1.2 失败 = 2 条连接，不再多试", 2, server.acceptedConnections.get())
            } finally {
                client.close()
            }
        }
    }

    @Test
    fun sessionClient_timeout_isNotRetried() {
        SilentTcpServer().use { server ->
            val client = SessionClient("127.0.0.1", server.port, timeoutMs = 400, pinHex = selfSignedPin)
            try {
                client.connect()
                fail("对端不说话必须超时")
            } catch (e: Exception) {
                assertTrue("要报超时：$e", e is SocketTimeoutException || e.findCause<SocketTimeoutException>() != null)
                assertEquals("超时不重试", 1, server.accepted.get())
            } finally {
                client.close()
            }
        }
    }

    @Test
    fun directProbe_fallsBackToTls12() {
        tls12OnlyServer().use { server ->
            val pin = DirectProbe.identity(
                "127.0.0.1",
                server.port,
                connectTimeoutMs = 2_000,
                handshakeTimeoutMs = 3_000,
            )
            assertEquals(selfSignedPin, pin)
            assertEquals("1.3 失败一次 + 1.2 重试一次", 2, server.acceptedConnections.get())
        }
    }

    @Test
    fun fileChannel_fallsBackToTls12() {
        val serverDone = CountDownLatch(1)
        tls12OnlyServer { socket ->
            try {
                SrpHostScript.readText(socket.inputStream)
                TlsTestServer.writeFrame(socket, """{"ok":true,"max_tasks":4,"max_bytes":1048576}""")
                Thread.sleep(300)
            } finally {
                serverDone.countDown()
            }
        }.use { server ->
            val transport = FileChannelTransport(
                config = FileChannelTransport.Config(
                    host = "127.0.0.1",
                    port = server.port,
                    token = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
                    pinHex = selfSignedPin,
                    timeoutMs = 4_000,
                ),
            )
            try {
                assertTrue("1.2 对端也必须连上：${transport.failure}", transport.connect())
                assertEquals("TLSv1.2", transport.negotiatedProtocol)
                assertTrue("服务端脚本必须跑完才有结论", serverDone.await(5, TimeUnit.SECONDS))
                assertEquals("1.3 失败一次 + 1.2 重试一次", 2, server.acceptedConnections.get())
            } finally {
                transport.close()
            }
        }
    }

    @Test
    fun signalingWire_fallsBackToTls12() {
        tls12OnlyServer().use { server ->
            val wire = TlsWire(
                "127.0.0.1",
                server.port,
                TlsPin.trustManagers(listOf(selfSignedPin)),
                timeoutMs = 3_000,
            )
            try {
                wire.connect()
                assertEquals("TLSv1.2", wire.tlsVersion)
                assertEquals(selfSignedPin, wire.verifiedPin)
                assertEquals("1.3 失败一次 + 1.2 重试一次", 2, server.acceptedConnections.get())
            } finally {
                wire.close()
            }
        }
    }

    /** 接受 TCP 但永远不回字节：用来证明握手超时不会触发 1.2 重试。 */
    private class SilentTcpServer : Closeable {
        private val server = ServerSocket(0, 16, InetAddress.getByName("127.0.0.1"))
        val accepted = AtomicInteger(0)
        private val sockets = ArrayList<Socket>()
        private val thread = Thread({
            while (true) {
                val socket = try {
                    server.accept()
                } catch (_: Exception) {
                    return@Thread
                }
                accepted.incrementAndGet()
                synchronized(sockets) { sockets.add(socket) }
            }
        }, "silent-tcp-server").apply {
            isDaemon = true
            start()
        }

        val port: Int get() = server.localPort

        override fun close() {
            runCatching { server.close() }
            synchronized(sockets) {
                sockets.forEach { runCatching { it.close() } }
                sockets.clear()
            }
            thread.join(1_000)
        }
    }
}
