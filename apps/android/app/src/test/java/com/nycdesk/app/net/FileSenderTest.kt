package com.nycdesk.app.net

import com.nycdesk.app.protocol.FileInbound
import com.nycdesk.app.protocol.FileMsg
import com.nycdesk.app.protocol.FileRejectReason
import com.nycdesk.app.protocol.Json
import com.nycdesk.app.protocol.long
import com.nycdesk.app.protocol.str
import org.junit.Assert.*
import org.junit.Test

/**
 * 文件发送端的状态机（NYCD-141）。
 *
 * 这组用例钉的是四件事，每一件都在真机上有过对应的劣化方式：
 *   1. **只按窗口发**（超窗会写出对端接不下的数据流）；
 *   2. **成功只有一个判据**（对端校验并落盘的确认），否则"发完了"会被显示成"传成功了"（COL-98）；
 *   3. **每种拒绝原因都有独立文案**（"传输失败"四个字没法让人决定下一步做什么）；
 *   4. **不拖累输入与视频**：每拍有字节上界、有输入排队就立刻让路。
 */
class FileSenderTest {

    private val sha = ByteArray(32) { (it * 3).toByte() }

    private fun sender(transport: TestFileTransport, clock: () -> Long = { 0L }) =
        FileSender(transport, clock, newTransferId = { "t-1" })

    private fun accepting(sender: FileSender, transport: TestFileTransport, source: FileSource) {
        assertTrue(sender.offer(source, sha))
        assertEquals(FileSender.State.Offering, sender.state)
        sender.onAccept(FileInbound.Accept("t-1", 0, FileMsg.CHUNK_BYTES.toLong()))
        assertEquals(FileSender.State.Sending, sender.state)
        assertTrue(transport.control.isNotEmpty())
    }

    @Test
    fun `完整时序 offer_accept_按窗口发块_done_对端确认后才算成功`() {
        val transport = TestFileTransport()
        // 速率给足：块大小按链路速率折成 50ms 的量，速率未知时块是 1 KB，
        // 那时"三块"的说法就不成立了（窗口会被 64 个 1 KB 的小块填满）。
        transport.linkRate = 64L * 1024L * 1024L
        val sender = sender(transport)
        val source = MemorySource(size = 3L * FileMsg.CHUNK_BYTES)
        accepting(sender, transport, source)

        // 窗口 = 正好一块：发完一块就停，等下一次 accept。
        var guard = 0
        while (sender.sentBytes < FileMsg.CHUNK_BYTES && guard++ < 64) sender.pump()
        assertEquals(FileMsg.CHUNK_BYTES.toLong(), sender.sentBytes)
        assertFalse("窗口耗尽后一拍都不许多发", sender.pump())
        assertTrue(sender.windowWaits > 0)

        sender.onAccept(FileInbound.Accept("t-1", FileMsg.CHUNK_BYTES.toLong(), FileMsg.CHUNK_BYTES.toLong()))
        guard = 0
        while (sender.sentBytes < 2L * FileMsg.CHUNK_BYTES && guard++ < 64) sender.pump()
        sender.onAccept(FileInbound.Accept("t-1", 2L * FileMsg.CHUNK_BYTES.toLong(), FileMsg.CHUNK_BYTES.toLong()))
        guard = 0
        while (!sender.awaitingVerify && guard++ < 64) sender.pump()

        assertTrue("末块发完必须自动发 file_done", sender.awaitingVerify)
        assertEquals("发完不等于成功：等对端校验确认之前状态仍是 Sending", FileSender.State.Sending, sender.state)

        val chunks = transport.chunks()
        assertEquals(3, chunks.size)
        assertEquals(listOf(0L, FileMsg.CHUNK_BYTES.toLong(), 2L * FileMsg.CHUNK_BYTES), chunks.map { it.long("offset") })
        val done = transport.doneMessages().single()
        assertEquals(true, done["ok"])
        assertEquals(3L * FileMsg.CHUNK_BYTES, done.long("size"))
        val offer = Json.parse(transport.control.first()) as Map<*, *>
        assertEquals(
            "file_done 里的 sha256 必须与 offer 是同一值",
            offer.str("sha256"),
            done.str("sha256"),
        )

        sender.onAccept(FileInbound.Accept("t-1", 3L * FileMsg.CHUNK_BYTES, 0))
        assertEquals("对端回 window=0 且 resume_from=size 才是成功", FileSender.State.Done, sender.state)
        assertTrue("结束后必须关掉源文件", source.closed)
    }

    @Test
    fun `超窗必须被自己拒绝——窗口小于一次想发的量时只发窗口那么多`() {
        val transport = TestFileTransport()
        transport.linkRate = 10L * 1024L * 1024L // 速率足够大：块大小否则会盖过窗口
        val sender = sender(transport)
        val source = MemorySource(size = 1024L * 1024L)
        assertTrue(sender.offer(source, sha))
        // 窗口 3000 < 一块 64 KB 的一半：这一拍最多只能发 3000 字节。
        sender.onAccept(FileInbound.Accept("t-1", 0, 3000))

        repeat(8) { sender.pump() }
        assertEquals("只许发窗口那么多（3000 字节），一块 64 KB 都不行", 3000L, sender.sentBytes)

        // 信用前移但额度变小时，绝对上界是 resume_from + window。
        sender.onAccept(FileInbound.Accept("t-1", 3000, 100))
        repeat(8) { sender.pump() }
        assertEquals("任意一次 accept 之后都不许越过 resume_from + window", 3100L, sender.sentBytes)

        // 反向证据：窗口放开之后必须真的能继续走，否则"没超窗"也可能只是"根本没发"。
        sender.onAccept(FileInbound.Accept("t-1", 3100, FileMsg.CHUNK_BYTES.toLong()))
        repeat(8) { sender.pump() }
        assertTrue("窗口放开后必须能继续发：${sender.sentBytes}", sender.sentBytes > 3100L)
    }

    @Test
    fun `五种拒绝原因都有各自的文案，任意两条不相等`() {
        val texts = FileRejectReason.entries.map { reason ->
            FileTransferText.failure(FileSendFailure.Rejected(reason))
        }
        assertEquals(FileRejectReason.entries.size, texts.toSet().size)
        for (i in texts.indices) {
            for (j in texts.indices) {
                if (i != j) assertNotEquals("原因 ${FileRejectReason.entries[i]} 与 ${FileRejectReason.entries[j]} 文案撞了", texts[i], texts[j])
            }
        }
        // 每种文案都要说清"下一步做什么"：只写"失败"等于没说。
        assertTrue(texts[FileRejectReason.NoSpace.ordinal].contains("空间"))
        assertTrue(texts[FileRejectReason.Denied.ordinal].contains("拒"))
        assertTrue(texts[FileRejectReason.Busy.ordinal].contains("重试"))
        assertTrue(texts[FileRejectReason.TooLarge.ordinal].contains("上限"))
        assertTrue(texts[FileRejectReason.Unsupported.ordinal].contains("升级"))
    }

    @Test
    fun `同一实例完成一次后第二次 offer 必须重新出发并走到 Done`() {
        // R-01：控制器按连接复用同一个 FileSender。终态之后还能再 offer 是"同一会话传第二份"
        // 的前提；旧实现直接 return false 且 failure 仍是 null，调用方连一行失败记录都没有。
        val transport = TestFileTransport()
        var issued = 0
        val sender = FileSender(transport, { 0L }, newTransferId = { "t-${++issued}" })
        val first = MemorySource(size = 1024, name = "a.bin")
        assertTrue(sender.offer(first, sha))
        sender.onAccept(FileInbound.Accept("t-1", 0, FileMsg.CHUNK_BYTES.toLong()))
        var guard = 0
        while (!sender.awaitingVerify && guard++ < 64) sender.pump()
        sender.onAccept(FileInbound.Accept("t-1", 1024, 0))
        assertEquals(FileSender.State.Done, sender.state)

        val second = MemorySource(size = 1024, name = "b.bin")
        assertTrue("终态之后第二份必须能出发", sender.offer(second, sha))
        assertEquals(FileSender.State.Offering, sender.state)
        assertEquals("b.bin", sender.name)
        assertEquals("t-2", sender.transferId)
        assertNull("上一份的结局不许带进新一份", sender.failure)

        sender.onAccept(FileInbound.Accept("t-2", 0, FileMsg.CHUNK_BYTES.toLong()))
        guard = 0
        while (!sender.awaitingVerify && guard++ < 64) sender.pump()
        sender.onAccept(FileInbound.Accept("t-2", 1024, 0))
        assertEquals("第二份也必须走到 Done", FileSender.State.Done, sender.state)
        assertTrue("第二份的源文件结束时要关掉", second.closed)
    }

    @Test
    fun `对端拒绝后状态是 Failed 且原因落在 failure 上`() {
        val transport = TestFileTransport()
        val sender = sender(transport)
        accepting(sender, transport, MemorySource(size = 10_000))
        sender.onReject(FileInbound.Reject("t-1", FileRejectReason.NoSpace))
        assertEquals(FileSender.State.Failed, sender.state)
        assertEquals(FileSendFailure.Rejected(FileRejectReason.NoSpace), sender.failure)
        assertFalse("被拒之后一拍都不许再发", sender.pump())
    }

    @Test
    fun `取消中途发送会发出 file_cancel 并落到 Cancelled`() {
        val transport = TestFileTransport()
        val sender = sender(transport)
        accepting(sender, transport, MemorySource(size = 4L * FileMsg.CHUNK_BYTES))
        repeat(2) { sender.pump() }
        assertTrue(sender.sentBytes > 0)
        sender.cancel("用户取消了发送")

        val cancel = transport.control.map { Json.parse(it) as Map<*, *> }.last()
        assertEquals("t-1", cancel.str("transfer_id"))
        assertEquals("用户取消了发送", cancel.str("reason"))
        assertEquals(FileSender.State.Cancelled, sender.state)
        assertEquals(FileSendFailure.LocalCancelled, sender.failure)
    }

    @Test
    fun `对端中止传输显示成中断而不是被拒`() {
        val transport = TestFileTransport()
        val sender = sender(transport)
        accepting(sender, transport, MemorySource(size = 4096))
        sender.onCancel(FileInbound.Cancel("t-1", "host shutdown"))
        assertEquals(FileSender.State.Cancelled, sender.state)
        val text = FileTransferText.failure(sender.failure!!)
        assertTrue("必须说清是对方中止：$text", text.contains("对方中止"))
        assertNotEquals(
            "被拒与中断是两种结局，文案不许撞",
            FileTransferText.failure(FileSendFailure.Rejected(FileRejectReason.Denied)),
            text,
        )
    }

    @Test
    fun `等不到对端校验确认就是失败，而不是成功`() {
        var now = 0L
        val transport = TestFileTransport()
        val sender = FileSender(transport, { now }, newTransferId = { "t-1" })
        accepting(sender, transport, MemorySource(size = 1024))
        var guard = 0
        while (!sender.awaitingVerify && guard++ < 64) sender.pump()
        assertTrue(sender.awaitingVerify)

        now = FileSender.VERIFY_TIMEOUT_MS - 1
        sender.pump()
        assertEquals("还没到点不许判失败", FileSender.State.Sending, sender.state)

        now = FileSender.VERIFY_TIMEOUT_MS + 1
        sender.pump()
        assertEquals(FileSender.State.Failed, sender.state)
        assertEquals(FileSendFailure.VerifyTimeout, sender.failure)
        assertTrue(FileTransferText.failure(sender.failure!!).contains("校验"))
    }

    @Test
    fun `对端要求的续传起点超过已发字节时立刻停下并告诉对端`() {
        val transport = TestFileTransport()
        val sender = sender(transport)
        accepting(sender, transport, MemorySource(size = 8L * FileMsg.CHUNK_BYTES))
        repeat(2) { sender.pump() }
        val sent = sender.sentBytes
        sender.onAccept(FileInbound.Accept("t-1", sent + 1, FileMsg.CHUNK_BYTES.toLong()))
        assertEquals(FileSender.State.Failed, sender.state)
        assertEquals(FileSendFailure.PeerResumeAhead(sent + 1, sent), sender.failure)
        val cancel = transport.control.map { Json.parse(it) as Map<*, *> }.last()
        assertTrue("必须给对端一条 file_cancel", cancel.containsKey("reason"))
    }

    @Test
    fun `单次 pump 有时间片上界——一轮发不完一份文件`() {
        val transport = TestFileTransport()
        transport.linkRate = 0L // 速率未知时从最小块（1 KB）起步
        val sender = sender(transport)
        val source = MemorySource(size = 8L * 1024 * 1024)
        accepting(sender, transport, source)
        sender.onAccept(FileInbound.Accept("t-1", 0, 64L * 1024 * 1024))

        val before = sender.sentBytes
        sender.pump()
        val onePump = sender.sentBytes - before
        assertTrue("一拍必须有字节上界：发了 $onePump", onePump <= FileSender.MAX_BYTES_PER_PUMP)
        assertTrue("一拍也不该空转：发了 $onePump", onePump > 0)
        assertTrue("块数也有上界", sender.chunkCount <= FileSender.MAX_CHUNKS_PER_PUMP)

        // 反向证据：这些上界不是为了"什么都不发"——多拍之后确实能把 8 MB 传完。
        var guard = 0
        while (!sender.awaitingVerify && guard++ < 10_000) sender.pump()
        assertTrue("多拍之后必须真的发完：${sender.sentBytes}", sender.awaitingVerify)
    }

    @Test
    fun `有输入排队时文件块立刻让路`() {
        val transport = TestFileTransport()
        val sender = sender(transport)
        accepting(sender, transport, MemorySource(size = 10L * FileMsg.CHUNK_BYTES))
        sender.onAccept(FileInbound.Accept("t-1", 0, 10L * FileMsg.CHUNK_BYTES))
        val before = sender.sentBytes
        transport.inputQueued = true
        assertFalse("有输入待发时这一拍不许发文件块", sender.pump())
        assertEquals(before, sender.sentBytes)
        transport.inputQueued = false
        assertTrue("输入走了之后必须继续发", sender.pump())
        assertTrue(sender.sentBytes > before)
    }

    @Test
    fun `隔离断言——大文件传输进行中，持续到来的帧与输入都没有被卡住`() {
        // 假出站口同时模型化三件事：入站帧流、输入机会、文件块。断言的是**交互**：
        // 每一轮里入站帧都被处理掉（文件块没有霸占会话循环），输入每轮都有机会发，
        // 而两次机会之间文件最多只搬一拍的量。
        val inbound = ArrayDeque<String>()
        var inboundProcessed = 0
        var inputOpportunities = 0
        var bytesSinceInput = 0L
        var maxBytesBetweenInputs = 0L
        val transport = object : FileTransport {
            override fun sendControl(json: String): Boolean = true

            override fun sendBulk(json: String): Boolean {
                val body = Json.parse(json) as Map<*, *>
                val encoded = body.str("data")
                val bytes = if (encoded == null) 0 else com.nycdesk.app.protocol.Base64.decode(encoded).size
                bytesSinceInput += bytes
                maxBytesBetweenInputs = maxOf(maxBytesBetweenInputs, bytesSinceInput)
                return true
            }

            override fun inputPending(): Boolean = inbound.isNotEmpty()

            override fun linkBytesPerSecond(): Long = 1024L * 1024L
        }
        val sender = FileSender(transport, { 0L }, newTransferId = { "t-1" })
        val source = MemorySource(size = 8L * 1024 * 1024)
        assertTrue(sender.offer(source, sha))
        sender.onAccept(FileInbound.Accept("t-1", 0, 8L * 1024 * 1024))

        var rounds = 0
        var attempts = 0
        while (sender.sentBytes < source.size && attempts++ < 100_000) {
            rounds++
            // 持续到来的入站帧（视频帧 / 统计 / 对端信用）。
            inbound += "frame"
            // 会话循环在两次 pump 之间把入站帧处理完 —— 这正是"文件没有占死循环"的判据。
            while (inbound.isNotEmpty()) {
                inbound.removeFirst()
                inboundProcessed++
            }
            sender.pump()
            // 每轮都给输入一次机会（真实会话里输入与文件共享同一条写通道）。
            inputOpportunities++
            bytesSinceInput = 0
        }

        assertEquals("传输必须真的走完", source.size, sender.sentBytes)
        assertEquals("入站帧一条都不许漏", 0, inbound.size)
        assertTrue("每一轮都处理到了入站帧：$inboundProcessed", inboundProcessed == rounds)
        assertTrue("输入机会必须一直存在：$inputOpportunities", inputOpportunities == rounds)
        assertTrue(
            "两次输入机会之间最多只能搬一个时间片的字节：$maxBytesBetweenInputs",
            maxBytesBetweenInputs <= FileSender.MAX_BYTES_PER_PUMP,
        )
    }

    @Test
    fun `队列满时文件块重试同一块，不推进偏移也不丢数据`() {
        val transport = TestFileTransport()
        val sender = sender(transport)
        accepting(sender, transport, MemorySource(size = 3L * FileMsg.CHUNK_BYTES))
        sender.onAccept(FileInbound.Accept("t-1", 0, 3L * FileMsg.CHUNK_BYTES))
        transport.refuseBulk = true
        assertFalse(sender.pump())
        assertEquals(0L, sender.sentBytes)
        transport.refuseBulk = false
        assertTrue(sender.pump())
        assertEquals("重试时读的还是同一块（offset 0）", 0L, transport.chunks().first().long("offset"))
    }

    @Test
    fun `零字节文件也能走完整条路径`() {
        val transport = TestFileTransport()
        val sender = sender(transport)
        accepting(sender, transport, MemorySource(size = 0))
        sender.pump()
        assertTrue(sender.awaitingVerify)
        assertEquals(0, transport.chunks().size)
        assertEquals(0L, transport.doneMessages().single().long("size"))
        sender.onAccept(FileInbound.Accept("t-1", 0, 0))
        assertEquals(FileSender.State.Done, sender.state)
    }

    @Test
    fun `对端给出的起点会被当作读文件的位置（断点续传）`() {
        val transport = TestFileTransport()
        transport.linkRate = 64L * 1024L * 1024L
        val sender = sender(transport)
        val source = MemorySource(size = 4L * FileMsg.CHUNK_BYTES)
        assertTrue(sender.offer(source, sha))
        sender.onAccept(FileInbound.Accept("t-1", 2L * FileMsg.CHUNK_BYTES, FileMsg.CHUNK_BYTES.toLong()))
        sender.pump()
        assertEquals(
            "必须从对端认可的起点开始发，而不是从 0",
            2L * FileMsg.CHUNK_BYTES,
            transport.chunks().first().long("offset"),
        )
        assertEquals(3L * FileMsg.CHUNK_BYTES, sender.sentBytes)
    }

    @Test
    fun `源文件读不出来时如实失败，不补零`() {
        val transport = TestFileTransport()
        val sender = sender(transport)
        val broken = object : FileSource {
            override val name = "gone.bin"
            override val size = 1000L
            override fun read(offset: Long, want: Int): ByteArray = ByteArray(0)
            override fun close() {}
        }
        assertTrue(sender.offer(broken, sha))
        sender.onAccept(FileInbound.Accept("t-1", 0, 100_000))
        sender.pump()
        assertEquals(FileSender.State.Failed, sender.state)
        assertTrue(sender.failure is FileSendFailure.SourceBroken)
        assertTrue(transport.bulk.isEmpty())
        // NYCD-360：源读失败也必须给对端一条 file_cancel，否则宿主接收器一直挂 Active
        // 直到整条连接断开才 abandoned。
        val cancel = transport.control.map { Json.parse(it) as Map<*, *> }.last()
        assertEquals("t-1", cancel.str("transfer_id"))
        assertTrue("必须带 reason：${transport.control.last()}", cancel.containsKey("reason"))
    }

    @Test
    fun `源文件读抛异常时同样发 file_cancel`() {
        val transport = TestFileTransport()
        val sender = sender(transport)
        val broken = object : FileSource {
            override val name = "gone.bin"
            override val size = 1000L
            override fun read(offset: Long, want: Int): ByteArray =
                throw java.io.IOException("Bad file descriptor")
            override fun close() {}
        }
        assertTrue(sender.offer(broken, sha))
        sender.onAccept(FileInbound.Accept("t-1", 0, 100_000))
        sender.pump()
        assertEquals(FileSender.State.Failed, sender.state)
        assertTrue(sender.failure is FileSendFailure.SourceBroken)
        val cancel = transport.control.map { Json.parse(it) as Map<*, *> }.last()
        assertEquals("t-1", cancel.str("transfer_id"))
        assertTrue("必须带 reason：${transport.control.last()}", cancel.containsKey("reason"))
    }
}
