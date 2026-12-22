package com.nycdesk.app.protocol

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 独立文件通道四条消息的线上口径（schema_rev 33，id 59..64）。
 *
 * 断言全部围绕**键集合**：会话消息是裸 JSON，对端只能看"有哪些键"来判别。少一个键的
 * 表现是「对端当未知消息忽略」—— 文件通道停在 hello 阶段，两端日志都干净，而用户看到
 * 的是"文件传不过去"。
 */
class FileChannelMsgTest {

    private fun keys(json: String): Set<String> =
        (Json.parse(json) as Map<*, *>).keys.map { it as String }.toSet()

    @Test
    fun `hello 只带 token 与 version`() {
        val json = FileChannelMsg.hello("a".repeat(64))
        assertEquals(setOf("token", "version"), keys(json))
        val body = Json.parse(json) as Map<*, *>
        assertEquals(1, (body["version"] as Number).toInt())
    }

    @Test
    fun `control 只带 transfer_id 与 action`() {
        val pause = FileChannelMsg.control("t1", FileChannelMsg.Action.PAUSE)
        assertEquals(setOf("transfer_id", "action"), keys(pause))
        assertEquals("Pause", (Json.parse(pause) as Map<*, *>)["action"])

        val resume = FileChannelMsg.control("t1", FileChannelMsg.Action.RESUME)
        assertEquals("Resume", (Json.parse(resume) as Map<*, *>)["action"])
    }

    @Test
    fun `resume 的 offset 不会写成负数`() {
        val json = FileChannelMsg.resume("t1", -5)
        assertEquals(0L, (Json.parse(json) as Map<*, *>)["offset"])
    }

    @Test
    fun `公告按 expires_ms 判别，缺 available 就是坏包`() {
        val body = Json.parse(
            """{"available":true,"port":7813,"token":"ab","expires_ms":30000,""" +
                """"max_tasks":4,"max_bytes":1024}""",
        ) as Map<*, *>
        assertEquals(FileChannelMsg.FILE_CHANNEL, FileChannelMsg.classify(body))
        val announce = FileChannelMsg.parseAnnounce(body)!!
        assertTrue(announce.available)
        assertEquals(7813, announce.port)
        assertEquals(30000L, announce.expiresMs)

        // available 缺失 = 坏包：不能默认成 true（那会让主控端去连一个不存在的端口）。
        assertNull(FileChannelMsg.parseAnnounce(mapOf("port" to 7813)))
    }

    @Test
    fun `ready 按 max_tasks 判别，ok=false 带错误码`() {
        val body = Json.parse(
            """{"ok":false,"max_tasks":0,"max_bytes":0,"error_code":"FILE_CHANNEL_TOKEN_EXPIRED"}""",
        ) as Map<*, *>
        assertEquals(FileChannelMsg.FILE_CHANNEL_READY, FileChannelMsg.classify(body))
        val ready = FileChannelMsg.parseReady(body)!!
        assertFalse(ready.ok)
        assertEquals("FILE_CHANNEL_TOKEN_EXPIRED", ready.errorCode)
    }

    @Test
    fun `任务状态按 rate_bps 判别，空 transfer_id 直接丢掉`() {
        val body = Json.parse(
            """{"transfer_id":"t1","direction":"client_to_host","name":"a.bin",""" +
                """"transferred":10,"total":20,"rate_bps":1024,"state":"active"}""",
        ) as Map<*, *>
        assertEquals(FileChannelMsg.FILE_TASK_STATUS, FileChannelMsg.classify(body))
        val status = FileChannelMsg.parseTaskStatus(body)!!
        assertEquals("t1", status.transferId)
        assertEquals(1024L, status.rateBps)

        // 空 id 不可寻址（暂停/取消都按 id 找）：建出来只会是一条永远动不了的幽灵任务。
        assertNull(
            FileChannelMsg.parseTaskStatus(
                mapOf("transfer_id" to "", "rate_bps" to 1),
            ),
        )
    }

    @Test
    fun `控制消息按 action 判别`() {
        val body = Json.parse("""{"transfer_id":"t1","action":"Pause"}""") as Map<*, *>
        assertEquals(FileChannelMsg.FILE_TASK_CONTROL, FileChannelMsg.classify(body))
    }

    @Test
    fun `文件族消息不会被本族认领`() {
        // 判别顺序错了就会把 file_offer 当成 file_channel_hello（它也可能带 token？不，
        // 但 file_chunk 带 data/crc32c）。这里钉住"本族只认自己那五个键"。
        val offer = Json.parse(
            """{"transfer_id":"t1","direction":"client_to_host","name":"a","size":1,"sha256":"x"}""",
        ) as Map<*, *>
        assertNull(FileChannelMsg.classify(offer))
    }
}
