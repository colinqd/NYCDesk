package com.nycdesk.app.protocol

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 文件族六条消息的线上口径（schema_rev 21）。
 *
 * 这里的断言全部围绕**键集合**：会话消息是裸 JSON，对端只能看"有哪些键"来判别消息，
 * 少一个键的表现是「对端当未知消息忽略」—— 传输停在 offer 阶段，两边日志都干净。
 */
class FileMsgTest {

    private fun keys(json: String): Set<String> =
        (Json.parse(json) as Map<*, *>).keys.map { it as String }.toSet()

    private val sha = ByteArray(32) { it.toByte() }

    @Test
    fun `Crc32C 与标准测试向量一致`() {
        // "123456789" 的 CRC32C 终值是 0xE3069283（iSCSI/RFC 3720 附录的公认值）。
        // 与 native common/crc32c.cpp 同一个多项式，否则每一块都会被对端判成坏块。
        assertEquals(0xE3069283.toInt(), Crc32c.of("123456789".toByteArray(Charsets.US_ASCII)))
        assertEquals(0, Crc32c.of(ByteArray(0)))
    }

    @Test
    fun `file_offer 的键集合与 schema 逐字一致`() {
        val json = FileMsg.offer(
            transferId = "t-1",
            name = "报告.pdf",
            size = 1234,
            sha256 = sha,
        )
        assertEquals(
            setOf("transfer_id", "direction", "name", "size", "sha256", "resume_from"),
            keys(json),
        )
        // 上传到指定远端目录：target_dir 只在有值时才出现（老宿主不认这个键也不会被空串干扰）。
        assertEquals(
            setOf("transfer_id", "direction", "name", "size", "sha256", "resume_from", "target_dir"),
            keys(FileMsg.offer("t-2", "a.bin", 5, sha, targetDir = "Docs")),
        )
        val body = Json.parse(json) as Map<*, *>
        assertEquals("t-1", body.str("transfer_id"))
        assertEquals("client_to_host", body.str("direction"))
        assertEquals(1234L, body.long("size"))
        // bytes 在 wire 上是 base64（与 native EncodeFileOffer 的 Base64Encode 一致）
        assertArrayEquals(sha, Base64.decode(body.str("sha256")!!))
    }

    @Test
    fun `file_accept 与 file_reject 的键集合`() {
        assertEquals(
            setOf("transfer_id", "resume_from", "window_bytes"),
            keys(FileMsg.accept("t", 4096, 8192)),
        )
        assertEquals(
            setOf("transfer_id", "reason"),
            keys(FileMsg.reject("t", FileRejectReason.NoSpace)),
        )
        assertEquals("NoSpace", (Json.parse(FileMsg.reject("t", FileRejectReason.NoSpace)) as Map<*, *>).str("reason"))
    }

    @Test
    fun `file_chunk 的 crc32c 是这块数据自己的值且以无符号十进制出现`() {
        val data = ByteArray(1024) { (it * 7).toByte() }
        val json = FileMsg.chunk("t", 4096, data)
        assertEquals(setOf("transfer_id", "offset", "data", "crc32c"), keys(json))
        val body = Json.parse(json) as Map<*, *>
        assertEquals(4096L, body.long("offset"))
        assertArrayEquals(data, Base64.decode(body.str("data")!!))
        val wire = body.long("crc32c")!!
        assertEquals("u32 必须以无符号十进制写出去", Crc32c.of(data).toLong() and 0xFFFFFFFFL, wire)
        assertTrue("无符号值不许是负数", wire >= 0L)
    }

    @Test
    fun `file_done 与 file_cancel 的键集合`() {
        assertEquals(
            setOf("transfer_id", "size", "sha256", "ok"),
            keys(FileMsg.done("t", 99, sha, ok = true)),
        )
        assertEquals(setOf("transfer_id", "reason"), keys(FileMsg.cancel("t", "user cancelled")))
    }

    @Test
    fun `六条消息都能原样解析回来（判别按结构而不是靠顺序）`() {
        assertTrue(FileMsg.parse(FileMsg.accept("t", 10, 20)) is FileInbound.Accept)
        assertEquals(
            FileInbound.Accept("t", 10, 20),
            FileMsg.parse(FileMsg.accept("t", 10, 20)),
        )
        assertEquals(
            FileInbound.Reject("t", FileRejectReason.Busy),
            FileMsg.parse(FileMsg.reject("t", FileRejectReason.Busy)),
        )
        val chunk = FileMsg.parse(FileMsg.chunk("t", 7, byteArrayOf(1, 2, 3)))
        assertTrue(chunk is FileInbound.Chunk)
        chunk as FileInbound.Chunk
        assertEquals(7L, chunk.offset)
        assertArrayEquals(byteArrayOf(1, 2, 3), chunk.data)

        val done = FileMsg.parse(FileMsg.done("t", 3, sha, ok = false))
        assertTrue(done is FileInbound.Done)
        done as FileInbound.Done
        assertEquals(false, done.ok)
        assertArrayEquals(sha, done.sha256)

        // 本端只会发出 client_to_host 的 offer，所以收到的 host_to_client 只能从线上原文验：
        // 解析必须两个方向都认（宿主发的下载 offer 走同一条消息）。
        val remoteOffer = """{"transfer_id":"t","direction":"host_to_client","name":"a.bin","size":5,"sha256":"${Base64.encode(sha)}","resume_from":0}"""
        val offer = FileMsg.parse(remoteOffer)
        assertTrue(offer is FileInbound.Offer)
        offer as FileInbound.Offer
        assertEquals("a.bin", offer.name)
        assertEquals(FileMsg.DIRECTION_HOST_TO_CLIENT, offer.direction)

        assertEquals(FileInbound.Cancel("t", "磁盘满"), FileMsg.parse(FileMsg.cancel("t", "磁盘满")))
    }

    @Test
    fun `reason 能解析成枚举才是 reject_否则是 cancel`() {
        // 协议里 reject.reason 是枚举、cancel.reason 是自由文本：这条判据区分二者。
        // 判反的后果是"用户取消"被显示成"对方因某种原因拒绝"，而字符串无法解释。
        val reject = FileMsg.parse("""{"transfer_id":"t","reason":"TooLarge"}""")
        assertEquals(FileInbound.Reject("t", FileRejectReason.TooLarge), reject)
        val cancel = FileMsg.parse("""{"transfer_id":"t","reason":"too large for me"}""")
        assertEquals(FileInbound.Cancel("t", "too large for me"), cancel)
    }

    @Test
    fun `不是文件族的消息一律返回 null`() {
        // 判别键是 transfer_id：其它任何消息（输入/视频反馈/统计）都不该被这里吃掉。
        assertNull(FileMsg.parse("""{"kind":"MouseMove","seq":1}"""))
        assertNull(FileMsg.parse("""{"recv_bytes":1,"interval_ms":1000}"""))
        assertNull(FileMsg.parse("not json"))
        assertNull(FileMsg.parse("""{"transfer_id":"t"}"""))
    }

    @Test
    fun `五种拒绝原因都能从 wire 名解析`() {
        val wires = listOf("NoSpace", "Denied", "Busy", "TooLarge", "Unsupported")
        assertEquals(
            wires,
            wires.map { FileRejectReason.fromWire(it)!!.wire },
        )
        assertNull(FileRejectReason.fromWire("NoSpace!"))
    }
}
