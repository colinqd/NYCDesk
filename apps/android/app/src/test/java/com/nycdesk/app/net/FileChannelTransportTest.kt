package com.nycdesk.app.net

import com.nycdesk.app.protocol.FileChannelMsg
import com.nycdesk.app.support.MainActivitySource
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.InputStream
import java.net.InetAddress
import java.net.ServerSocket
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicReference

/**
 * 独立文件通道的**传输层**（schema_rev 33）：拨号、TLS 1.3 首选/1.2 回退、hello → ready、读线程分派。
 *
 * 为什么必须补这一条：`FileChannelTransport` 在 2026-12-22 之前**零自动化覆盖** ——
 * 拨号、TLS、`file_channel_hello` / `file_channel_ready` 握手、读线程分派只经过编译。
 * 而它是用户硬要求「文件不走画面通道」的唯一落地路径。真机验收能证明它当时通了，
 * 证明不了下次改动没把它弄坏。
 *
 * 假的东西只有一处：服务端是 [TlsTestServer]（真 TLS、真证书夹具、真帧格式），
 * 客户端是**生产**的 [FileChannelTransport]。**不做**真实文件传输、续传、暂停、限速 ——
 * 那些属于 `FileTransferController` 那一层，且真机验过。
 *
 * 帧格式与真被控端一致：`[u32 LE 长度][payload]`（见 `FrameIo`）。
 */
class FileChannelTransportTest {

    private companion object {
        const val TOKEN = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"

        /** 令牌校验通过。注意不能带 `token` / `expires_ms`：那两条是别的消息的判别键。 */
        const val READY_OK = """{"ok":true,"max_tasks":4,"max_bytes":1048576}"""

        /** 一条任务状态：判别键是 `rate_bps`（本族唯一）。 */
        const val TASK_STATUS =
            """{"transfer_id":"t-1","name":"a.bin","transferred":1024,"total":2048,""" +
                """"rate_bps":512,"state":"sending"}"""
    }

    private fun pinOf(resource: String): String =
        TlsPin.spkiPin(TlsTestServer.certificate(resource).publicKey.encoded)

    /**
     * 读一条**原始**帧的长度，不跳过空帧 —— 心跳判据必须看得见零长帧。
     *
     * 为什么不复用 [SrpHostScript.readText]：它按设计跳过空帧（那是给业务帧用的），
     * 用它数心跳会恒为 0，于是"客户端没发心跳"和"读法看不见心跳"分不开。
     */
    private fun readFrameLength(input: InputStream): Int {
        val header = ByteArray(4)
        var read = 0
        while (read < header.size) {
            val n = input.read(header, read, header.size - read)
            if (n <= 0) return -1
            read += n
        }
        val length = (header[0].toInt() and 0xFF) or
            ((header[1].toInt() and 0xFF) shl 8) or
            ((header[2].toInt() and 0xFF) shl 16) or
            ((header[3].toInt() and 0xFF) shl 24)
        var skipped = 0
        while (skipped < length) {
            val n = input.read(ByteArray(length - skipped))
            if (n <= 0) return -1
            skipped += n
        }
        return length
    }

    /**
     * 拨号 + TLS 1.3 首选/1.2 回退 + hello/ready + 读线程分派，一条用例走完四跳。
     *
     * 为什么合成一条而不是拆四条：这四跳是**同一条连接的生命周期**，拆开就要为每一跳
     * 各起一个服务端、各握一次手，而它们之间没有独立的失败模式 —— 任何一跳断了，
     * 后面的断言都跑不到。合成一条反而能一眼看出断在哪一跳（每跳一个断言）。
     */
    @Test
    fun dialsTls13SendsHelloAndDispatchesInbound() {
        val helloSeen = AtomicReference<String?>(null)
        val statusSeen = AtomicReference<FileChannelMsg.TaskStatus?>(null)
        val serverDone = CountDownLatch(1)

        val server = TlsTestServer(
            certResource = "selfsigned.pem",
            keyResource = "selfsigned.key",
            afterHandshake = { socket ->
                try {
                    // ① hello 必须是这条连接上的**第一条**消息（被控端在收到它之前不解析任何东西）。
                    helloSeen.set(SrpHostScript.readText(socket.inputStream))
                    // ② 令牌有效 → ready。
                    TlsTestServer.writeFrame(socket, READY_OK)
                    // ③ 推一条任务状态，验读线程真的在分派。
                    TlsTestServer.writeFrame(socket, TASK_STATUS)
                    // 留出时间让客户端读完；关太快会变成"读线程还没跑就 EOF"。
                    Thread.sleep(600)
                } finally {
                    serverDone.countDown()
                }
            },
        )

        val transport = FileChannelTransport(
            config = FileChannelTransport.Config(
                host = "127.0.0.1",
                port = server.port,
                token = TOKEN,
                pinHex = pinOf("selfsigned.pem"),
                timeoutMs = 4_000,
            ),
            callbacks = FileChannelTransport.Callbacks(
                onTaskStatus = { statusSeen.set(it) },
            ),
        )

        try {
            assertTrue("拨号必须成功，实际失败原因：${transport.failure}", transport.connect())

            assertEquals(
                "被控端支持 1.3/1.2；首选 1.3，协商到 1.2 时功能一切正常，只有版本号能说出来",
                "TLSv1.3",
                transport.negotiatedProtocol,
            )

            assertTrue("服务端脚本必须跑完才有结论", serverDone.await(5, TimeUnit.SECONDS))

            val hello = helloSeen.get()
            assertNotNull("文件通道上的第一条消息必须是 file_channel_hello", hello)
            assertEquals(
                "hello 的判别键是 token，且必须原样带上公告里那个一次性令牌",
                FileChannelMsg.FILE_CHANNEL_HELLO,
                FileChannelMsg.classify(com.nycdesk.app.protocol.Json.parse(hello!!) as Map<*, *>),
            )
            assertTrue("hello 必须带令牌，实际：$hello", hello.contains(TOKEN))

            val status = statusSeen.get()
            assertNotNull("读线程必须把 file_task_status 分派到 onTaskStatus", status)
            assertEquals("t-1", status!!.transferId)
            assertEquals(1024L, status.transferred)
            assertEquals(512L, status.rateBps)
        } finally {
            transport.close()
            server.close()
        }
    }

    /**
     * 令牌被拒（`ok=false`）时**如实失败**，不是"连上了但什么都不通"。
     *
     * 这条钉的是退回口径：上层据此回到会话内文件族，而不是让用户对着一条永远连不上的通道等。
     */
    @Test
    fun refusedTokenFailsWithTheErrorCodeInsteadOfHanging() {
        val server = TlsTestServer(
            certResource = "selfsigned.pem",
            keyResource = "selfsigned.key",
            afterHandshake = { socket ->
                SrpHostScript.readText(socket.inputStream)
                TlsTestServer.writeFrame(
                    socket,
                    """{"ok":false,"max_tasks":4,"max_bytes":1048576,""" +
                        """"error_code":"FILE_CHANNEL_TOKEN_EXPIRED","message":"token expired"}""",
                )
                Thread.sleep(300)
            },
        )
        val transport = FileChannelTransport(
            config = FileChannelTransport.Config(
                host = "127.0.0.1",
                port = server.port,
                token = TOKEN,
                pinHex = pinOf("selfsigned.pem"),
                timeoutMs = 4_000,
            ),
        )
        try {
            assertTrue("令牌被拒必须返回 false", !transport.connect())
            assertTrue(
                "失败原因必须带错误码（上层按它决定退回），实际：${transport.failure}",
                transport.failure.contains("FILE_CHANNEL_TOKEN_EXPIRED"),
            )
        } finally {
            transport.close()
            server.close()
        }
    }

    /**
     * 被控端的**传输层心跳是空帧**，客户端必须当保活而不是协议错误。
     *
     * 这条钉的是 2026-12-22 真机上的 P0：`reader exit reason=file channel frame size
     * out of range: 0`。被控端在 `heartbeat_ms`（3s）后发第一拍心跳（零长载荷），
     * 客户端把 `size <= 0` 判成坏帧 → 关链 → 每场会话的文件通道都活不过 3 秒。
     *
     * 判据是**空帧之后业务帧还能到**：只断言"没抛异常"会被"读线程早就退出了"满足。
     */
    @Test
    fun emptyFrameFromHostIsAHeartbeatNotAProtocolError() {
        val statusSeen = AtomicReference<FileChannelMsg.TaskStatus?>(null)
        val serverDone = CountDownLatch(1)
        val server = TlsTestServer(
            certResource = "selfsigned.pem",
            keyResource = "selfsigned.key",
            afterHandshake = { socket ->
                try {
                    SrpHostScript.readText(socket.inputStream)
                    TlsTestServer.writeFrame(socket, READY_OK)
                    // 零长载荷 = 传输层心跳（与 native `channel.cpp` 的"空帧"同一条口径）。
                    TlsTestServer.writeFrame(socket, "")
                    // 心跳之后必须还能收到业务帧：这才是"通道没被心跳弄死"的判据。
                    TlsTestServer.writeFrame(socket, TASK_STATUS)
                    Thread.sleep(600)
                } finally {
                    serverDone.countDown()
                }
            },
        )
        val transport = FileChannelTransport(
            config = FileChannelTransport.Config(
                host = "127.0.0.1",
                port = server.port,
                token = TOKEN,
                pinHex = pinOf("selfsigned.pem"),
                timeoutMs = 4_000,
            ),
            callbacks = FileChannelTransport.Callbacks(
                onTaskStatus = { statusSeen.set(it) },
            ),
        )
        try {
            assertTrue("拨号必须成功，实际失败原因：${transport.failure}", transport.connect())
            assertTrue("服务端脚本必须跑完才有结论", serverDone.await(5, TimeUnit.SECONDS))
            assertTrue(
                "空帧之后通道必须还活着（ready 被心跳打掉 = 真机上那个 3 秒断）",
                transport.ready,
            )
            assertNotNull(
                "心跳空帧之后的 file_task_status 必须照常分派 —— 读线程不许被空帧打断",
                statusSeen.get(),
            )
            assertEquals("t-1", statusSeen.get()!!.transferId)
        } finally {
            transport.close()
            server.close()
        }
    }

    /**
     * 客户端必须**自己发心跳**：被控端按收到的任意字节刷新存活判定，
     * `heartbeat_ms × heartbeat_miss`（3s × 3 = 9s）内一个字节都没有就判死。
     *
     * 不发心跳的文件通道能连上、能握手，然后在 9 秒后静默消失 —— 而"连上了"的日志
     * 会让人以为它一直好着。这条用例数的是**零长帧的条数**，不是"有没有写过东西"。
     */
    @Test
    fun sendsHeartbeatsSoTheHostDoesNotDeclareItDead() {
        val heartbeats = AtomicInteger(0)
        val serverDone = CountDownLatch(1)
        val server = TlsTestServer(
            certResource = "selfsigned.pem",
            keyResource = "selfsigned.key",
            afterHandshake = { socket ->
                try {
                    SrpHostScript.readText(socket.inputStream)
                    TlsTestServer.writeFrame(socket, READY_OK)
                    socket.soTimeout = 1_500
                    val deadline = System.currentTimeMillis() + 3_000
                    while (System.currentTimeMillis() < deadline) {
                        val length = try {
                            readFrameLength(socket.inputStream)
                        } catch (_: java.net.SocketTimeoutException) {
                            continue
                        }
                        if (length < 0) break
                        if (length == 0) heartbeats.incrementAndGet()
                    }
                } finally {
                    serverDone.countDown()
                }
            },
        )
        val transport = FileChannelTransport(
            config = FileChannelTransport.Config(
                host = "127.0.0.1",
                port = server.port,
                token = TOKEN,
                pinHex = pinOf("selfsigned.pem"),
                timeoutMs = 4_000,
            ),
        )
        try {
            assertTrue("拨号必须成功，实际失败原因：${transport.failure}", transport.connect())
            assertTrue("服务端脚本必须跑完才有结论", serverDone.await(8, TimeUnit.SECONDS))
            assertTrue(
                "文件通道必须自己发心跳（2s 一拍）；被控端 9s 静默就判死，实际收到 " +
                    "${heartbeats.get()} 条零长帧",
                heartbeats.get() >= 1,
            )
        } finally {
            transport.close()
            server.close()
        }
    }

    /**
     * F-04：宿主接受 TCP 后不说话（半死/卡在 accept 之后），connect 必须按 timeoutMs 收口。
     *
     * 旧实现只给 TCP connect 设了超时，TLS 握手与读 `file_channel_ready` 都没有 soTimeout，
     * 这条线程会永久阻塞 —— 界面停在「连接中」且取消不了。
     */
    @Test
    fun silentServerTimesOutInsteadOfHangingForever() {
        val server = ServerSocket(0, 1, InetAddress.getByName("127.0.0.1"))
        val accepted = CountDownLatch(1)
        val serverThread = Thread({
            try {
                val socket = server.accept()
                accepted.countDown()
                Thread.sleep(5_000)
                socket.close()
            } catch (_: Exception) {
            }
        }, "silent-file-channel-server").apply {
            isDaemon = true
            start()
        }
        val transport = FileChannelTransport(
            config = FileChannelTransport.Config(
                host = "127.0.0.1",
                port = server.localPort,
                token = TOKEN,
                pinHex = pinOf("selfsigned.pem"),
                timeoutMs = 400,
            ),
        )
        try {
            val started = System.currentTimeMillis()
            assertTrue("接受 TCP 但不说话的宿主必须超时失败，不能永久卡住", !transport.connect())
            val elapsed = System.currentTimeMillis() - started
            assertTrue("超时必须按 timeoutMs 收口，实际 ${elapsed}ms", elapsed < 3_000)
            assertTrue("失败原因必须说清是超时：${transport.failure}", transport.failure.contains("timed out"))
            assertTrue("服务端必须真的接受了 TCP（否则测的是 connect 超时）", accepted.await(1, TimeUnit.SECONDS))
        } finally {
            transport.close()
            server.close()
            serverThread.interrupt()
        }
    }

    /**
     * F-04：握手卡住时 `close()` 必须能打断它（raw socket 在握手前就存进可 close 字段）。
     *
     * 旧实现 `socket = stream` 在 `TlsDial.wrap` 之后才赋值，握手期间 close() 关不到任何东西。
     */
    @Test
    fun closeInterruptsHandshakeInProgress() {
        val server = ServerSocket(0, 1, InetAddress.getByName("127.0.0.1"))
        val accepted = CountDownLatch(1)
        val serverThread = Thread({
            try {
                val socket = server.accept()
                accepted.countDown()
                Thread.sleep(5_000)
                socket.close()
            } catch (_: Exception) {
            }
        }, "silent-file-channel-server").apply {
            isDaemon = true
            start()
        }
        val transport = FileChannelTransport(
            config = FileChannelTransport.Config(
                host = "127.0.0.1",
                port = server.localPort,
                token = TOKEN,
                pinHex = pinOf("selfsigned.pem"),
                timeoutMs = 10_000,
            ),
        )
        try {
            val result = AtomicReference<Boolean?>(null)
            val dialer = Thread({ result.set(transport.connect()) }, "file-channel-dialer").apply {
                isDaemon = true
                start()
            }
            assertTrue("必须先连上 TCP 才能证明卡在握手", accepted.await(2, TimeUnit.SECONDS))
            Thread.sleep(100)
            val started = System.currentTimeMillis()
            transport.close()
            dialer.join(2_000)
            assertFalse("close() 必须能打断还在握手的连接", dialer.isAlive)
            assertEquals(false, result.get())
            assertTrue("close() 之后必须很快返回", System.currentTimeMillis() - started < 2_000)
        } finally {
            transport.close()
            server.close()
            serverThread.interrupt()
        }
    }

    /**
     * F-07 的接线：重复公告先关旧通道、旧公告的迟到结果不许覆盖新通道、会话结束关通道。
     */
    @Test
    fun repeatedAnnounceClosesOldTransportAndSessionEndClosesCurrent() {
        val clipboardFiles = MainActivitySource.textOf("MainActivityClipboardFiles.kt")
        val start = MainActivitySource.sectionIn(
            clipboardFiles,
            "internal fun MainActivity.startFileChannel(",
            "internal fun MainActivity.finishFileChannelConnect(",
        )
        assertTrue("startFileChannel 必须先关掉旧通道", start.contains("beginFileChannel()"))
        assertTrue("旧公告的拨号晚到时必须关掉自己", start.contains("transport.close()"))
        assertTrue("onClosed 必须按代次判断", start.contains("fileChannelGeneration.get() == generation"))
        assertTrue("旧通道断开必须按身份回退", start.contains("switching.fallBackToSession(transport)"))
        val attach = MainActivitySource.sectionIn(
            clipboardFiles,
            "internal fun MainActivity.attachFileTransfer(",
            "internal fun MainActivity.attachClipboard(",
        )
        assertTrue("新会话挂载前必须关闭上一场的文件通道", attach.contains("closeFileChannel()"))
        val session = MainActivitySource.textOf("MainActivitySession.kt")
        val close = MainActivitySource.sectionIn(
            session,
            "internal fun MainActivity.closeSessionResources()",
            "internal fun MainActivity.sessionDropped(",
        )
        assertTrue("会话结束必须关闭文件通道", close.contains("closeFileChannel()"))
    }

    /**
     * 空 pin 会话不拨文件通道（F-03）。
     *
     * 会话通道在「空 pin + 配对码」时靠 SRP 认宿主，但文件通道协议上只有一次性令牌、
     * 没有任何宿主身份证明 —— 空 pin 的 TLS 接受任意证书，主动 MITM 拿到 hello 里的
     * 令牌就能连真宿主。修法：这类会话禁用独立文件通道，退回会话内文件族。
     * 三层判据各钉一条：选路纯函数拒绝、Config 构造期拒绝、MainActivity 在拨号前就跳过。
     */
    @Test
    fun unpinnedSessionNeverDialsTheFileChannel() {
        assertNull("空 pin 会话（TlsUnpinned）必须被拒", pinnedFileChannelPin(null))
        assertNull("空白 pin 同样拒绝", pinnedFileChannelPin("  "))
        assertNull("格式非法的 pin 必须拒绝（不拿错 pin 去握手）", pinnedFileChannelPin("not-a-pin"))
        assertEquals("合法 pin 归一化为小写 hex", "ab".repeat(32), pinnedFileChannelPin("AB".repeat(32)))

        assertThrows(IllegalArgumentException::class.java) {
            FileChannelTransport.Config(host = "127.0.0.1", port = 1, token = TOKEN, pinHex = "")
        }

        val clipboardFiles = MainActivitySource.textOf("MainActivityClipboardFiles.kt")
        val start = MainActivitySource.sectionIn(
            clipboardFiles,
            "internal fun MainActivity.startFileChannel(",
            "internal fun MainActivity.finishFileChannelConnect(",
        )
        val gate = start.indexOf("pinnedFileChannelPin(dial.pinHex)")
        val dials = start.indexOf("FileChannelTransport(")
        assertTrue("startFileChannel 必须先取可钉住的 pin", gate >= 0)
        assertTrue("空 pin 时必须在构造/拨号 FileChannelTransport 之前就返回", dials > gate)
        assertTrue("跳过时必须在文件面板上留下说明", start.contains("空 pin 会话不认证宿主"))
    }
}
