package com.nycdesk.app.net

import com.nycdesk.app.protocol.Crc32c
import com.nycdesk.app.protocol.FileInbound
import com.nycdesk.app.protocol.FileMsg
import com.nycdesk.app.protocol.Json
import com.nycdesk.app.protocol.long
import org.junit.Assert.*
import org.junit.Test
import java.io.File
import java.security.MessageDigest

/**
 * 文件接收端（NYCD-234 的下载方向）。
 *
 * 这组用例钉四件事，每一件在真机上都有一个对应的"看起来成功、文件却是坏的"：
 *   1. 块偏移必须连续、CRC 必须对上 —— 对不上就整份作废，绝不把坏块写进文件；
 *   2. 整文件 SHA-256 校验通过才算成功（DONE 的唯一来源）；
 *   3. 只有 `.part` 已经存在的字节才会被请求为续传起点（重复字节不重下）；
 *   4. 落盘前的名字必须是基名（含路径成分的 offer 直接拒）。
 *
 * 夹具：临时目录建在 `java.io.tmpdir` 下的唯一名字，析构时删干净（测试不许在用户机器上
 * 留持久状态）；进程内跑，不需要 Android 运行时。
 */
class FileReceiverTest {
    private val root: File = File(System.getProperty("java.io.tmpdir"), "nycd-recv-" + System.nanoTime())

    @org.junit.After
    fun cleanup() {
        root.deleteRecursively()
    }

    private fun shaOf(bytes: ByteArray): ByteArray = MessageDigest.getInstance("SHA-256").digest(bytes)

    private fun offer(
        name: String,
        bytes: ByteArray,
        id: String = "t-1",
        resumeFrom: Long = 0,
    ): FileInbound.Offer =
        FileInbound.Offer(
            transferId = id,
            direction = FileMsg.DIRECTION_HOST_TO_CLIENT,
            name = name,
            size = bytes.size.toLong(),
            sha256 = shaOf(bytes),
            resumeFrom = resumeFrom,
        )

    private fun chunk(bytes: ByteArray, offset: Int, length: Int = bytes.size - offset): FileInbound.Chunk {
        val slice = bytes.copyOfRange(offset, offset + length)
        return FileInbound.Chunk(
            transferId = "t-1",
            offset = offset.toLong(),
            data = slice,
            crc32c = Crc32c.of(slice).toLong() and 0xFFFFFFFFL,
        )
    }

    private fun done(bytes: ByteArray): FileInbound.Done =
        FileInbound.Done("t-1", bytes.size.toLong(), shaOf(bytes), true)

    private fun acceptOf(json: String): Map<*, *> = Json.parse(json) as Map<*, *>

    @Test
    fun `完整接收——accept 给窗口，chunk 落盘，done 校验后改名并回 window=0`() {
        val transport = TestFileTransport()
        val receiver = FileReceiver(transport)
        val bytes = "hello world".toByteArray()
        assertTrue(receiver.begin(offer("note.txt", bytes), root))
        assertTrue(receiver.pump().progressed)
        assertEquals(1, transport.control.size)
        val accept = acceptOf(transport.control[0])
        assertEquals(0L, accept.long("resume_from"))
        assertEquals(FileReceiver.WINDOW_BYTES, accept.long("window_bytes"))

        receiver.onChunk(chunk(bytes, 0))
        assertTrue(receiver.pump().progressed)
        receiver.onDone(done(bytes))

        val result = receiver.pump().result
        assertNotNull(result)
        assertTrue(result!!.ok)
        assertEquals("hello world", File(result.path).readText())
        // 最后一条 accept 的 window=0 是"已校验并落盘"的唯一确认。
        val last = acceptOf(transport.control.last())
        assertEquals(0L, last.long("window_bytes"))
        assertEquals(bytes.size.toLong(), last.long("resume_from"))
        assertNull("结局只能取一次", receiver.pump().result)
        assertFalse(receiver.active)
    }

    @Test
    fun `CRC 不符——整份作废，不留下坏文件`() {
        val transport = TestFileTransport()
        val receiver = FileReceiver(transport)
        val bytes = "payload".toByteArray()
        assertTrue(receiver.begin(offer("bad.bin", bytes), root))
        receiver.pump()
        receiver.onChunk(
            FileInbound.Chunk(
                transferId = "t-1",
                offset = 0,
                data = bytes,
                crc32c = 0x1234L, // 故意错
            ),
        )
        val result = receiver.pump().result
        assertNotNull(result)
        assertFalse(result!!.ok)
        assertTrue(result.detail.contains("CRC32C"))
        assertFalse("坏块不许留在磁盘上", File(root, "bad.bin.part").exists())
        assertFalse(File(root, "bad.bin").exists())
    }

    @Test
    fun `续传——已有 part 文件的字节计入 resume_from，只补剩下的`() {
        val transport = TestFileTransport()
        val receiver = FileReceiver(transport)
        val bytes = "0123456789".toByteArray()
        root.mkdirs()
        File(root, "resume.bin.part").writeBytes(bytes.copyOfRange(0, 4))
        // offer.resume_from = 4：这就是我们那条 file_get 的 offset，对端会从第 5 个字节开始发。
        assertTrue(receiver.begin(offer("resume.bin", bytes, resumeFrom = 4), root))
        receiver.pump()
        val accept = acceptOf(transport.control.single())
        assertEquals(4L, accept.long("resume_from"))
        receiver.onChunk(chunk(bytes, 4))
        assertTrue(receiver.pump().progressed)
        receiver.onDone(done(bytes))
        val result = receiver.pump().result
        assertNotNull(result)
        assertTrue(result!!.ok)
        assertEquals("0123456789", File(result.path).readText())
    }

    @Test
    fun `残留 part 与这次请求的起点不一致——整份作废从头收，不拼出坏文件`() {
        // 真机上撞得到的场景：上次下载到 4 字节就断了，这次界面按"从头下"发 offset=0。
        // 如果接收端仍按自己的 .part 长度续，对端从 0 发的第一块就对不上（"块偏移不连续"），
        // 用户看到的是"下载失败"而没有一次成功的重试。
        val transport = TestFileTransport()
        val receiver = FileReceiver(transport)
        val bytes = "0123456789".toByteArray()
        root.mkdirs()
        File(root, "stale.bin.part").writeBytes("XXXX".toByteArray())
        assertTrue(receiver.begin(offer("stale.bin", bytes, id = "t-2", resumeFrom = 0), root))
        assertTrue(receiver.pump().progressed)
        assertEquals(0L, acceptOf(transport.control.single()).long("resume_from"))
        receiver.onChunk(
            FileInbound.Chunk("t-2", 0, bytes, Crc32c.of(bytes).toLong() and 0xFFFFFFFFL),
        )
        assertTrue(receiver.pump().progressed)
        receiver.onDone(FileInbound.Done("t-2", bytes.size.toLong(), shaOf(bytes), true))
        val result = receiver.pump().result
        assertNotNull(result)
        assertTrue(result!!.ok)
        assertEquals("0123456789", File(result.path).readText())
    }

    @Test
    fun `文件名含路径成分——直接拒，不写到别处`() {
        val transport = TestFileTransport()
        val receiver = FileReceiver(transport)
        val bytes = "x".toByteArray()
        assertTrue(receiver.begin(offer("../evil.txt", bytes), root))
        val result = receiver.pump().result
        assertNotNull(result)
        assertFalse(result!!.ok)
        assertTrue(result.detail.contains("文件名不安全"))
    }

    @Test
    fun `Windows 保留设备名——与 native 同一张表，NUL 与 CON 等一律拒`() {
        // 口径对齐的证伪点：native `IsSafeFileName` 拒这些名字，Kotlin 若放行，"两端同一口径"
        // 的断言就是假的。四个名字覆盖两组判定（四词 + COM/LPT 数字位），不是只测一个词。
        val transport = TestFileTransport()
        val receiver = FileReceiver(transport)
        val bytes = "x".toByteArray()
        for (name in listOf("NUL", "con.txt", "COM1", "LPT9.log")) {
            assertTrue("begin($name) 必须受理后才谈名字安检", receiver.begin(offer(name, bytes), root))
            val result = receiver.pump().result
            assertNotNull("$name 必须被拒", result)
            assertFalse("$name 不是安全名字", result!!.ok)
            assertTrue("$name：${result.detail}", result.detail.contains("文件名不安全"))
            assertFalse("$name 不许落盘", File(root, name).exists())
        }
        // 反向证据：表外的普通名字照常能落盘 —— 上面的断言不能靠"什么都拒"变绿。
        assertTrue(receiver.begin(offer("NUL.txt.txt", bytes), root))
        receiver.pump()
        receiver.onChunk(chunk(bytes, 0))
        receiver.pump()
        receiver.onDone(done(bytes))
        val ok = receiver.pump().result
        assertNotNull(ok)
        assertTrue("NUL.txt.txt 的词干是 NUL.txt，不是保留名：$ok", ok!!.ok)
    }
}
