package com.nycdesk.app.net

import com.nycdesk.app.protocol.Crc32c
import com.nycdesk.app.protocol.FileInbound
import com.nycdesk.app.protocol.FileMsg
import com.nycdesk.app.protocol.Json
import com.nycdesk.app.protocol.long
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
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

    private fun offer(name: String, bytes: ByteArray, id: String = "t-1"): FileInbound.Offer =
        FileInbound.Offer(
            transferId = id,
            direction = FileMsg.DIRECTION_HOST_TO_CLIENT,
            name = name,
            size = bytes.size.toLong(),
            sha256 = shaOf(bytes),
            resumeFrom = 0,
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
        assertTrue(receiver.begin(offer("resume.bin", bytes), root))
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
}
