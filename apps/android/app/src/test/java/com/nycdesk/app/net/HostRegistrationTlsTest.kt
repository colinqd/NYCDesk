package com.nycdesk.app.net

import com.nycdesk.app.protocol.Json
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.BufferedReader
import java.io.BufferedWriter
import java.io.Closeable
import java.io.InputStreamReader
import java.io.OutputStreamWriter
import java.util.Collections
import java.util.concurrent.CopyOnWriteArrayList
import javax.net.ssl.SSLSocket

/**
 * 注册的**真 TLS** 验收：pin 钉住身份、register 的字段真的按 schema 发、断线会重新注册。
 *
 * 为什么不能只用假连接：要证明的是「一次真实握手拿到的身份与列表里的 pin 对不上时被拒」，
 * 以及「我们写出的 NDJSON 确实是服务端/生成物认的那套键」。假的调用能证明状态机，
 * 证明不了 JSSE 与线格式。
 *
 * 服务端是 [TlsTestServer]（127.0.0.1 + 系统分配端口 + 自签夹具 `selfsigned.pem`）。
 * 期望 pin 来自**另一条路径**（`openssl x509 -pubkey | pkey -pubin -outform DER | dgst -sha256`，
 * 与 `DirectLinkRealTlsTest` 同一个常量），不是 `TlsPin.spkiPin` 自己算自己。
 */
class HostRegistrationTlsTest {

    /** 自签夹具 `selfsigned.pem` 的叶子 SPKI pin（独立算出的常量，见类注释）。 */
    private val expectedPin = "83856cb47aa93d3a9442d4ec9478f3f437c1a45c62cd106b0d42ea88377de4c6"

    /** 会说 `signaling.register` / `signaling.ping` 的最小服务端。 */
    private class FakeSignalingServer : Closeable {
        val bodies = CopyOnWriteArrayList<Map<String, Any?>>()
        private val sockets = CopyOnWriteArrayList<SSLSocket>()
        private val server = TlsTestServer(
            "selfsigned.pem",
            "selfsigned.key",
            afterHandshake = { socket ->
                sockets += socket
                Thread({ serve(socket) }, "fake-signaling").apply { isDaemon = true; start() }
            },
        )

        val port: Int get() = server.port

        fun closeClientSockets() {
            sockets.forEach { runCatching { it.close() } }
        }

        override fun close() {
            closeClientSockets()
            server.close()
        }

        private fun serve(socket: SSLSocket) {
            try {
                val reader = BufferedReader(InputStreamReader(socket.inputStream, Charsets.UTF_8))
                val writer = BufferedWriter(OutputStreamWriter(socket.outputStream, Charsets.UTF_8))
                while (true) {
                    val line = reader.readLine() ?: return
                    val envelope = Json.parse(line) as? Map<*, *> ?: continue
                    when ((envelope["id"] as? Number)?.toInt()) {
                        101 -> {
                            val body = envelope["body"] as? Map<*, *> ?: return
                            bodies += body.entries.associate { (key, value) -> key.toString() to value }
                            write(
                                writer,
                                Json.stringify(
                                    Json.obj(
                                        "id" to 108,
                                        "body" to Json.obj("device_id" to body["device_id"]),
                                    ),
                                ),
                            )
                        }

                        106 -> {
                            val body = envelope["body"] as? Map<*, *>
                            write(
                                writer,
                                Json.stringify(
                                    Json.obj(
                                        "id" to 112,
                                        "body" to Json.obj(
                                            "nonce" to body?.get("nonce"),
                                            "sent_at_ms" to 0,
                                            "server_at_ms" to 0,
                                        ),
                                    ),
                                ),
                            )
                        }
                    }
                }
            } catch (_: Exception) {
                // 对端关闭/测试收尾都是预期路径。
            }
        }

        private fun write(writer: BufferedWriter, line: String) {
            writer.write(line)
            writer.newLine()
            writer.flush()
        }
    }

    private class Harness(port: Int, pin: String) {
        val clock = RegistrationClock()
        val states: MutableList<HostRegistration.State> =
            Collections.synchronizedList(mutableListOf())
        val registration = HostRegistration(
            identity = FakeIdentity.ready(),
            addresses = FixedAddresses.lan("192.168.1.5"),
            retry = HostRegistration.RetryConfig(
                heartbeatMs = 150L,
                backoffFirstMs = 100L,
                minStepMs = 50L,
                jitterPercent = 0,
            ),
        ).attach { states += it }

        private val request = hostRequest(
            server = serverEntry(host = "127.0.0.1", port = port, pin = pin),
            pairCode = "abcd1234",
            listenPort = 7812,
            sessionPin = "e".repeat(64),
        )

        fun start() = registration.start(request)
        fun stop() = registration.stop()
        fun await(predicate: (HostRegistration.State) -> Boolean): HostRegistration.State =
            awaitState(states, timeoutMs = 5_000L, predicate = predicate)
    }

    @Test
    fun `pin 与服务器出示的身份不符时拒绝，一次注册都没有发生`() {
        FakeSignalingServer().use { server ->
            val harness = Harness(server.port, pin = "c".repeat(64))
            try {
                harness.start()
                val refused = harness.await { it is HostRegistration.State.Refused }
                    as HostRegistration.State.Refused
                assertEquals("TLS_PIN_MISMATCH", refused.code)
                assertTrue(refused.reason.contains("服务器给的是"))
                Thread.sleep(150)
                assertTrue("握手没通过就不该有 register", server.bodies.isEmpty())
                assertTrue(harness.states.none { it is HostRegistration.State.Reconnecting })
            } finally {
                harness.stop()
            }
        }
    }

    @Test
    fun `真 TLS 注册成功，字段按 schema 落线，断线后自动重新注册`() {
        FakeSignalingServer().use { server ->
            val harness = Harness(server.port, pin = expectedPin)
            try {
                harness.start()
                val online = harness.await { it is HostRegistration.State.Online }
                    as HostRegistration.State.Online
                assertEquals("TLSv1.3", online.tlsVersion)
                assertEquals("按 pin 校验通过的服务器身份要如实带回", expectedPin, online.verifiedPin)

                val body = server.bodies.first()
                assertEquals(
                    "键集合必须与 schema_rev 19 的 register 一致",
                    setOf("device_id", "pub_key", "pair_code", "candidates", "capabilities", "profile", "session_pin"),
                    body.keys,
                )
                assertEquals("ABCD1234", body["pair_code"])
                assertTrue("设备 id 必须来自身份指纹", (body["device_id"] as String).startsWith("nycdesk-host-"))
                assertTrue("pub_key 是 base64 编码的 SPKI", (body["pub_key"] as String).isNotEmpty())
                assertEquals("会话证书 pin 要随注册上报（主控端只输配对码时靠它）", "e".repeat(64), body["session_pin"])
                val candidates = body["candidates"] as List<*>
                assertEquals(1, candidates.size)
                val candidate = candidates.first() as Map<*, *>
                assertEquals("192.168.1.5", candidate["addr"])
                assertEquals(7812L, (candidate["port"] as Number).toLong())
                assertEquals("tcp", candidate["proto"])
                assertEquals("host", candidate["kind"])
                assertEquals(listOf("input", "video"), body["capabilities"])
                assertEquals("office", body["profile"])

                // 断线：关掉服务器这一侧的 socket，客户端心跳必然读到 EOF。
                server.closeClientSockets()
                harness.await { it is HostRegistration.State.Reconnecting }
                harness.await { state ->
                    state is HostRegistration.State.Online &&
                        synchronized(harness.states) {
                            harness.states.count { it is HostRegistration.State.Online }
                        } >= 2
                }
                assertTrue("断线后必须重新注册：${server.bodies.size}", server.bodies.size >= 2)
                assertNotNull("第二次注册同样带配对码", server.bodies[1]["pair_code"])
            } finally {
                harness.stop()
            }
        }
    }
}
