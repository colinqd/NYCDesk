package com.nycdesk.app.net

import com.nycdesk.app.protocol.Crc32c
import com.nycdesk.app.protocol.FileInbound
import com.nycdesk.app.protocol.FileMsg
import com.nycdesk.app.protocol.FileRejectReason
import com.nycdesk.app.protocol.Json
import com.nycdesk.app.protocol.long
import com.nycdesk.app.protocol.str
import org.junit.Assert.*
import org.junit.Test
import java.io.File
import java.security.MessageDigest
import java.util.Collections
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean

/**
 * 控制器：把状态机挂到自己的线程上，并把结果推成界面行。
 *
 * 这里钉的是"接线"而不是协议（协议在 [FileSenderTest]）：入站 accept 能推进、文件真传完后
 * 只有对端确认才落到 DONE、对端的接收要约能出现在面板上并被如实拒绝。
 */
class FileTransferControllerTest {

    @Test
    fun `完整链路——send 之后自动算 sha 发 offer，对端确认后行落到 DONE`() {
        val transport = TestFileTransport()
        val controller = FileTransferController(transport)
        controller.start()
        try {
            val source = MemorySource(size = 1024, name = "f.bin")
            assertTrue(controller.send(source))
            waitUntil("offer 发出去") { transport.control.any { it.contains("\"direction\"") } }
            val offer = Json.parse(transport.control.first { it.contains("\"direction\"") }) as Map<*, *>
            assertEquals("f.bin", offer.str("name"))
            assertEquals(1024L, offer.long("size"))
            assertNotNull("整文件 sha256 必须真的算出来", offer.str("sha256"))
            val id = offer.str("transfer_id")!!

            controller.onFileInbound(FileInbound.Accept(id, 0, 8192))
            waitUntil("块发完并发出 file_done") {
                transport.bulk.any { (Json.parse(it) as Map<*, *>).containsKey("ok") }
            }
            waitUntil("面板上是「等待对方校验」") {
                controller.snapshot().rows.firstOrNull()?.stage == TransferStage.VERIFYING
            }
            assertFalse(
                "对端没确认之前不许出现成功",
                controller.snapshot().rows.any { it.stage == TransferStage.DONE },
            )

            controller.onFileInbound(FileInbound.Accept(id, 1024, 0))
            waitUntil("确认之后落到 DONE") {
                controller.snapshot().rows.any { it.stage == TransferStage.DONE }
            }
        } finally {
            controller.stop()
        }
    }

    @Test
    fun `被拒时面板上留下那一行和具体原因`() {
        val transport = TestFileTransport()
        val controller = FileTransferController(transport)
        controller.start()
        try {
            assertTrue(controller.send(MemorySource(size = 512, name = "f.bin")))
            waitUntil("offer 发出去") { transport.control.isNotEmpty() }
            val id = (Json.parse(transport.control.first()) as Map<*, *>).str("transfer_id")!!
            controller.onFileInbound(FileInbound.Reject(id, FileRejectReason.NoSpace))
            waitUntil("失败那一行留在面板上") {
                controller.snapshot().rows.any { it.stage == TransferStage.FAILED }
            }
            val row = controller.snapshot().rows.first { it.stage == TransferStage.FAILED }
            assertTrue("原因必须写进这一行：${row.detail}", row.detail.contains("磁盘空间"))
        } finally {
            controller.stop()
        }
    }

    @Test
    fun `对端的接收要约出现在面板上，接收后真的开始收并回 accept`() {
        // NYCD-234：接收端有实现了（下载就是它），所以「接收」不再是回 Unsupported，
        // 而是回一条带信用窗口的 accept，并在面板上出现一行"下载中"。
        val downloads = File(System.getProperty("java.io.tmpdir"), "nycd-ctrl-" + System.nanoTime())
        downloads.mkdirs()
        val transport = TestFileTransport()
        val controller = FileTransferController(transport, downloads = downloads)
        controller.start()
        try {
            controller.onFileInbound(
                FileInbound.Offer(
                    transferId = "peer-1",
                    direction = FileMsg.DIRECTION_HOST_TO_CLIENT,
                    name = "报告.pdf",
                    size = 2048,
                    sha256 = ByteArray(32),
                    resumeFrom = 0,
                ),
            )
            val offer = controller.snapshot().offers.single()
            assertEquals("报告.pdf", offer.name)

            controller.decideOffer("peer-1", accept = true)
            waitUntil("接收端回 accept") { transport.control.any { it.contains("\"window_bytes\"") } }
            val accept = Json.parse(transport.control.first { it.contains("\"window_bytes\"") }) as Map<*, *>
            assertEquals("peer-1", accept.str("transfer_id"))
            assertEquals(0L, accept.long("resume_from"))
            assertEquals(
                "没有窗口=对端一块都不会发",
                FileReceiver.WINDOW_BYTES,
                accept.long("window_bytes"),
            )
            waitUntil("面板上出现下载那一行") {
                controller.snapshot().rows.any { it.inbound && it.stage == TransferStage.SENDING }
            }
        } finally {
            controller.stop()
            downloads.deleteRecursively()
        }
    }

    @Test
    fun `接收要约走 decideOffer 后按真实 sha256 校验通过并落盘`() {
        // 复审 §2-1：IncomingOffer 曾丢掉 wire file_offer 的 sha256/resume_from，decideOffer
        // 拿全零 sha 去校验，用户点「接收」收完字节必报 SHA-256 不符。
        val downloads = File(System.getProperty("java.io.tmpdir"), "nycd-ctrl-land-" + System.nanoTime())
        downloads.mkdirs()
        val transport = TestFileTransport()
        val controller = FileTransferController(transport, downloads = downloads)
        controller.start()
        try {
            val bytes = "ABCDEFGH".toByteArray()
            val sha = MessageDigest.getInstance("SHA-256").digest(bytes)
            // 已有 4 字节 .part：offer 的 resume_from 必须原样进 accept，否则接收端会把
            // 残留截掉从头收，对端却从第 5 个字节开始发 —— 块偏移不连续。
            File(downloads, "报告.pdf.part").writeBytes(bytes.copyOfRange(0, 4))
            controller.onFileInbound(
                FileInbound.Offer(
                    transferId = "peer-land",
                    direction = FileMsg.DIRECTION_HOST_TO_CLIENT,
                    name = "报告.pdf",
                    size = bytes.size.toLong(),
                    sha256 = sha,
                    resumeFrom = 4,
                ),
            )
            val offer = controller.snapshot().offers.single()
            assertArrayEquals("要约必须带着 wire 的真实 sha256", sha, offer.sha256)
            assertEquals("要约必须带着 wire 的 resume_from", 4L, offer.resumeFrom)

            controller.decideOffer("peer-land", accept = true)
            waitUntil("接收端回 accept") {
                transport.control.any { (Json.parse(it) as Map<*, *>).containsKey("window_bytes") }
            }
            val accept = Json.parse(transport.control.first { it.contains("\"window_bytes\"") }) as Map<*, *>
            assertEquals("续传起点必须来自 offer.resume_from", 4L, accept.long("resume_from"))

            val rest = bytes.copyOfRange(4, bytes.size)
            controller.onFileInbound(
                FileInbound.Chunk("peer-land", 4, rest, Crc32c.of(rest).toLong() and 0xFFFFFFFFL),
            )
            controller.onFileInbound(FileInbound.Done("peer-land", bytes.size.toLong(), sha, true))
            waitUntil("校验通过并落到 DONE 行") {
                controller.snapshot().rows.any { it.id == "peer-land" && it.stage == TransferStage.DONE }
            }
            assertFalse(
                "真实 sha256 必须校验通过，不许落成 FAILED",
                controller.snapshot().rows.any { it.stage == TransferStage.FAILED },
            )
            val saved = File(downloads, "报告.pdf")
            assertTrue("文件必须真的落盘：${saved.absolutePath}", saved.isFile)
            assertArrayEquals("落盘内容必须与发来的一致", bytes, saved.readBytes())
        } finally {
            controller.stop()
            downloads.deleteRecursively()
        }
    }

    @Test
    fun `没有可写目录时接收要约如实回 Unsupported`() {
        // 拿不到应用目录（downloads = null）时**不许假装接受**：对端会一直等 chunk 的信用，
        // 而用户手里会有一个看起来"已接收"的记录。
        val transport = TestFileTransport()
        val controller = FileTransferController(transport)
        controller.start()
        try {
            controller.onFileInbound(
                FileInbound.Offer("peer-3", FileMsg.DIRECTION_HOST_TO_CLIENT, "x.bin", 10, ByteArray(32), 0),
            )
            controller.decideOffer("peer-3", accept = true)
            val reject = Json.parse(transport.control.single()) as Map<*, *>
            assertEquals(FileRejectReason.Unsupported.wire, reject.str("reason"))
            val row = controller.snapshot().rows.single()
            assertEquals(TransferStage.CANCELLED, row.stage)
            assertTrue(row.detail.contains("没有可写的应用目录"))
        } finally {
            controller.stop()
        }
    }

    @Test
    fun `拒绝要约回 Denied，与本机没有接收能力区分开`() {
        val transport = TestFileTransport()
        val controller = FileTransferController(transport)
        controller.start()
        try {
            controller.onFileInbound(
                FileInbound.Offer("peer-2", FileMsg.DIRECTION_HOST_TO_CLIENT, "a.bin", 10, ByteArray(32), 0),
            )
            controller.decideOffer("peer-2", accept = false)
            val reject = Json.parse(transport.control.single()) as Map<*, *>
            assertEquals(FileRejectReason.Denied.wire, reject.str("reason"))
        } finally {
            controller.stop()
        }
    }

    /**
     * 并发遍历发送记录：**测试线程在遍历、worker 线程在追加**，不许抛
     * `ConcurrentModificationException`（2026-12-13 B5，#42 的 CI 就是死在这一条上）。
     *
     * 为什么这不是"测试噪声"：`Collections.synchronizedList` 只同步单个操作，遍历是
     * 「取迭代器 + 逐个 next()」两步，不在同步范围内。夹具把这样一个可变集合直接交给读者，
     * 就有了两个所有者（worker 写、用例读）。修法是让所有权唯一：写者持有 backing list，
     * 读者只能拿到副本（[TestFileTransport.control] / [TestFileTransport.bulk] 现在是快照）。
     *
     * 这条用例必须真的在并发下遍历**完整集合**（`count {}` / `map {}` 而不是单点取值），
     * 并且要求 worker 确实在追加（等到足够多大宗帧），否则它是空跑。
     */
    @Test
    fun `并发遍历发送记录不抛 ConcurrentModificationException`() {
        val transport = TestFileTransport()
        val controller = FileTransferController(transport)
        controller.start()
        val failures = Collections.synchronizedList(mutableListOf<Throwable>())
        val stop = AtomicBoolean(false)
        val readers = (1..2).map { index ->
            Thread({
                try {
                    while (!stop.get()) {
                        transport.control.count { it.contains("\"type\"") }
                        transport.bulk.map { it.length }
                        controller.snapshot().rows.count { it.stage == TransferStage.SENDING }
                    }
                } catch (error: Throwable) {
                    failures += error
                }
            }, "file-reader-$index").apply {
                isDaemon = true
                start()
            }
        }
        var appended = 0
        try {
            assertTrue(controller.send(MemorySource(size = 8L * 1024 * 1024, name = "big.bin")))
            waitUntil("offer 发出去") { transport.control.isNotEmpty() }
            val id = (Json.parse(transport.control.first()) as Map<*, *>).str("transfer_id")!!
            controller.onFileInbound(FileInbound.Accept(id, 0, 256 * 1024))
            // 让 worker 真的在追加：等大宗帧到量，读者线程在整个过程中都在完整遍历。
            val deadline = System.currentTimeMillis() + 10_000
            while (System.currentTimeMillis() < deadline && transport.bulk.size < 200) {
                if (failures.isNotEmpty()) break
                Thread.sleep(5)
            }
            appended = transport.bulk.size
        } finally {
            stop.set(true)
            readers.forEach { it.join(2_000) }
            controller.stop()
        }
        // 先报读者线程的异常：它才是这条用例要抓的东西（并发遍历抛 CME）。
        assertTrue(
            "读者线程在遍历时抛了异常：${failures.firstOrNull()}",
            failures.isEmpty(),
        )
        assertTrue("worker 没真的在追加（只看到 $appended 帧），这条用例就白跑了", appended >= 200)
    }

    /**
     * R-01 的用户可见形态：同一会话连着传两份。
     *
     * 旧实现里第二份 `send()` 返回 true、界面却什么都没有 —— 控制器复用的 [FileSender] 在终态
     * 拒绝 `offer()`，而 `failure` 还是 null，于是连一行失败记录都生不出来（"点了没反应"）。
     * 这条用例从 `send()` 走到两次 DONE，钉的是"两份都在面板上"这个用户能看见的事实。
     */
    @Test
    fun `同一会话连续上传两份——第二份不许静默消失`() {
        val transport = TestFileTransport()
        val controller = FileTransferController(transport)
        controller.start()
        try {
            val first = uploadAndConfirm(controller, transport, "a.bin")
            val second = uploadAndConfirm(controller, transport, "b.bin")
            assertNotEquals("两份必须是两条独立传输", first, second)
            waitUntil("两份的 DONE 行都在面板上") {
                controller.snapshot().rows.count { it.stage == TransferStage.DONE } == 2
            }
        } finally {
            controller.stop()
        }
    }

    /** 走完一份上传：offer → 对端接受 → 发完 → 对端确认，返回这次的 transfer_id。 */
    private fun uploadAndConfirm(
        controller: FileTransferController,
        transport: TestFileTransport,
        name: String,
    ): String {
        val offersBefore = transport.control.count { it.contains("\"direction\"") }
        val doneBefore = transport.doneMessages().size
        assertTrue("$name 的 send() 必须受理", controller.send(MemorySource(size = 1024, name = name)))
        waitUntil("$name 的 offer 发出去") {
            transport.control.count { it.contains("\"direction\"") } > offersBefore
        }
        val offer = Json.parse(transport.control.last { it.contains("\"direction\"") }) as Map<*, *>
        val id = offer.str("transfer_id")!!
        controller.onFileInbound(FileInbound.Accept(id, 0, 8192))
        waitUntil("$name 发完并发出 file_done") { transport.doneMessages().size > doneBefore }
        waitUntil("$name 进入等待校验") {
            controller.snapshot().rows.any { it.id == id && it.stage == TransferStage.VERIFYING }
        }
        controller.onFileInbound(FileInbound.Accept(id, 1024, 0))
        waitUntil("$name 落到 DONE") {
            controller.snapshot().rows.any { it.id == id && it.stage == TransferStage.DONE }
        }
        return id
    }

    /**
     * 收一份下载（对端发 offer → 本端接受 → 一个块 + done），走到 DONE 行。
     *
     * 为什么要真的走完六份而不是直接往历史里塞六行：这条用例要的是 `pumpLoop` 每拍都会调
     * 的那条收尾路径，塞进去的行不经过它，测不到「被挤出之后会不会被补回来」。
     */
    private fun receiveOne(
        controller: FileTransferController,
        transport: TestFileTransport,
        name: String,
    ) {
        val id = "dl-" + name
        val bytes = "ABCD".toByteArray()
        val sha = MessageDigest.getInstance("SHA-256").digest(bytes)
        // 走真实的下载入口（file_get → 对端 offer 回音 → 接收端接手）：这条路上 offer 里的
        // sha256 是真实值，`decideOffer` 那条路会拿全零 sha 去校验，落成 FAILED。
        assertTrue("$name 的 file_get 必须受理", controller.requestDownload(name))
        controller.onFileInbound(
            FileInbound.Offer(
                transferId = id,
                direction = FileMsg.DIRECTION_HOST_TO_CLIENT,
                name = name,
                size = bytes.size.toLong(),
                sha256 = sha,
                resumeFrom = 0,
            ),
        )
        waitUntil("$name 的 accept 发出") {
            transport.control.any { frame ->
                (Json.parse(frame) as Map<*, *>).let {
                    it.str("transfer_id") == id && it.containsKey("window_bytes")
                }
            }
        }
        controller.onFileInbound(
            FileInbound.Chunk(id, 0, bytes, Crc32c.of(bytes).toLong() and 0xFFFFFFFFL),
        )
        controller.onFileInbound(FileInbound.Done(id, bytes.size.toLong(), sha, true))
        waitUntil("$name 落到 DONE 行") {
            controller.snapshot().rows.any { it.id == id && it.stage == TransferStage.DONE }
        }
    }

    /**
     * NYCD-360 根因：发送中收到信用更新会 `wake()` 推进线程，旧实现用 `Thread.interrupt()`，
     * 而 `ContentFileSource.read` 走的是可中断的 `FileChannel` —— 被 interrupt 会抛
     * `ClosedByInterruptException` **并关闭 fd**，真机上表现为传到大半突然 SourceBroken。
     *
     * 判据是「读盘期间来一条 accept，读盘线程不许被中断」+ 反向证据「发送继续推进」。
     */
    @Test
    fun `发送中收到信用更新不会打断正在读源文件的线程`() {
        val transport = TestFileTransport()
        val controller = FileTransferController(transport)
        controller.start()
        try {
            val inRead = CountDownLatch(1)
            val releaseRead = CountDownLatch(1)
            val interrupted = AtomicBoolean(false)
            var blockReads = false
            val source = object : FileSource {
                override val name = "big.bin"
                override val size = 4L * 1024 * 1024
                override fun read(offset: Long, want: Int): ByteArray {
                    if (blockReads && offset == 0L) {
                        inRead.countDown()
                        try {
                            releaseRead.await(2, TimeUnit.SECONDS)
                        } catch (_: InterruptedException) {
                            interrupted.set(true)
                            Thread.currentThread().interrupt()
                            throw java.io.IOException("interrupted while reading")
                        }
                    }
                    val n = minOf(want.toLong(), size - offset).toInt()
                    return ByteArray(n)
                }
                override fun close() = Unit
            }
            assertTrue(controller.send(source))
            waitUntil("offer 发出去") { transport.control.any { it.contains("\"direction\"") } }
            val id = (Json.parse(transport.control.first { it.contains("\"direction\"") }) as Map<*, *>)
                .str("transfer_id")!!
            blockReads = true
            controller.onFileInbound(FileInbound.Accept(id, 0, 64L * 1024))
            assertTrue("worker 必须进入读源文件", inRead.await(2, TimeUnit.SECONDS))
            // 读盘期间来一条信用更新（真实场景：对端每半个窗口回一条 accept）。
            controller.onFileInbound(FileInbound.Accept(id, 0, 128L * 1024))
            Thread.sleep(100)
            releaseRead.countDown()
            waitUntil("发送继续推进") {
                controller.snapshot().rows.any { it.sentBytes > 0 }
            }
            assertFalse("信用更新不许打断正在读盘的 worker", interrupted.get())
            assertFalse(
                "源文件不许因为信用更新被判 SourceBroken",
                controller.snapshot().rows.any { it.stage == TransferStage.FAILED },
            )
        } finally {
            controller.stop()
        }
    }

    /**
     * NYCD-360：源文件中途读失败时，控制器必须把 `file_cancel` 发出去并留下失败行。
     *
     * 旧实现 `FileSender.sendChunk` 的 SourceBroken 分支直接 `fail()` 不发 cancel，
     * 宿主接收器一直挂 Active，直到整条连接断开才 `abandoned`。
     */
    @Test
    fun `源文件中途读失败时发 file_cancel 并留下失败行`() {
        val transport = TestFileTransport()
        val controller = FileTransferController(transport)
        controller.start()
        try {
            var reads = 0
            val source = object : FileSource {
                override val name = "gone.bin"
                override val size = 1024L * 1024L
                override fun read(offset: Long, want: Int): ByteArray {
                    reads++
                    // 第 1 次是算整文件 sha256；第 2 次开始是发送块 —— 模拟 fd 被关掉。
                    if (reads >= 2) throw java.io.IOException("Bad file descriptor")
                    return ByteArray(want)
                }
                override fun close() = Unit
            }
            assertTrue(controller.send(source))
            waitUntil("offer 发出去") { transport.control.any { it.contains("\"direction\"") } }
            val id = (Json.parse(transport.control.first { it.contains("\"direction\"") }) as Map<*, *>)
                .str("transfer_id")!!
            controller.onFileInbound(FileInbound.Accept(id, 0, 1024L * 1024L))
            waitUntil("失败行出现") {
                controller.snapshot().rows.any { it.stage == TransferStage.FAILED }
            }
            val cancel = transport.control.map { Json.parse(it) as Map<*, *> }.last()
            assertEquals(id, cancel.str("transfer_id"))
            assertTrue("必须给对端 file_cancel：${transport.control.last()}", cancel.containsKey("reason"))
        } finally {
            controller.stop()
        }
    }

    /**
     * 收尾的幂等判据必须是「这条 transfer 已经收过尾」，不能是「历史里还有这一行」。
     *
     * 行会被 `maxHistory` 挤出（这里 6 条下载就够了），挤出之后再按「不在历史里」判断，
     * 就会拿 `currentName`/`sentBytes` 把旧行重新 `addFirst` —— 面板上那条上传突然跳回
     * 最前面，看起来比之后完成的六份下载都新。R-01 让「同一会话连续上传」成为常态之后，
     * 这条重排会被用户经常看到。
     */
    @Test
    fun `上传行被挤出历史后不会被重新收尾挪到最前`() {
        val downloads = File(System.getProperty("java.io.tmpdir"), "nycd-ctrl-retire-" + System.nanoTime())
        downloads.mkdirs()
        val transport = TestFileTransport()
        val controller = FileTransferController(transport, downloads = downloads)
        controller.start()
        try {
            val uploadId = uploadAndConfirm(controller, transport, "up.bin")
            waitUntil("上传行进了历史") { controller.snapshot().rows.any { it.id == uploadId } }

            receiveOne(controller, transport, "d1.bin")
            assertEquals(
                "上传行只是被新行挤到后面，位置不该被收尾逻辑改写",
                1,
                controller.snapshot().rows.indexOfFirst { it.id == uploadId },
            )

            (2..6).forEach { index -> receiveOne(controller, transport, "d$index.bin") }

            // 关键的一拍：worker 停下之前还会调若干次 retireIfFinished。旧判据（"历史里还有没有
            // 这一行"）会在这里把那条已挤出的上传行重新补到最前面，所以必须再等一会儿复查，
            // 而不是只查一次。
            Thread.sleep(400)
            val later = controller.snapshot().rows
            assertFalse(
                "被挤出的上传行不许被重新收尾补回：${later.map { it.name }}",
                later.any { it.id == uploadId },
            )
            assertEquals(
                "六份下载都该留在面板上（多出来的那条就是把旧行补回来的证据）",
                6,
                later.count { it.inbound && it.stage == TransferStage.DONE },
            )
        } finally {
            controller.stop()
            downloads.deleteRecursively()
        }
    }
}
