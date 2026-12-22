package com.nycdesk.app.net

import com.nycdesk.app.protocol.ClipboardMsg
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 剪贴板延迟渲染状态机（schema_rev 34）。
 *
 * 这里钉的是四条**会静默出错**的语义：
 *   1. 第一次 poll 只建立基线（会话刚建立就把用户几小时前复制的东西推过去是错的）；
 *   2. 请求的 seq 与当前不符 → `CLIPBOARD_STALE`，**不能**"那就给最新的"；
 *   3. 拼装遇到偏移不连续 → 丢掉整份**并且**回一条失败（只丢不报 = 界面永远转圈）；
 *   4. 写本机剪贴板之后要把序号记成"已看过"，否则下一拍会把自己写的内容推回对端。
 */
class ClipboardChannelTest {

    private class FakeBackend : ClipboardBackend {
        var seq = 0L
        var formats: List<ClipboardMsg.Format> = listOf(ClipboardMsg.Format.TEXT)
        var text = "hello"
        var bytes = ByteArray(0)
        var writes = 0

        override fun sequence(): Long = seq
        override fun describe(): LocalClipboard =
            LocalClipboard(seq = seq, formats = formats, textBytes = text.toByteArray().size.toLong())

        override fun read(format: ClipboardMsg.Format): ClipboardPayload? = when (format) {
            ClipboardMsg.Format.TEXT -> ClipboardPayload(format, text = text)
            ClipboardMsg.Format.PNG, ClipboardMsg.Format.DIB -> ClipboardPayload(format, bytes = bytes)
            ClipboardMsg.Format.FILES -> null
        }

        override fun write(payload: ClipboardPayload): Boolean {
            writes++
            seq += 1
            return true
        }
    }

    private class Sink {
        val sent = mutableListOf<String>()
        val assembled = mutableListOf<ClipboardMsg.Data>()
    }

    private fun wire(backend: ClipboardBackend?): Pair<ClipboardChannel, Sink> {
        val sink = Sink()
        val channel = ClipboardChannel(
            backend = backend,
            onSend = { sink.sent += it },
            onAssembled = { sink.assembled += it },
        )
        return channel to sink
    }

    private fun parse(json: String): Map<*, *> =
        com.nycdesk.app.protocol.Json.parse(json) as Map<*, *>

    @Test
    fun `第一次 poll 只建立基线，不推通知`() {
        val backend = FakeBackend().apply { seq = 42 }
        val (channel, sink) = wire(backend)
        channel.poll(1000)
        assertTrue(sink.sent.isEmpty())
        // 序号变了才推。
        backend.seq = 43
        channel.poll(2000)
        assertEquals(1, sink.sent.size)
        assertEquals(ClipboardMsg.CLIPBOARD, ClipboardMsg.classify(parse(sink.sent[0])))
    }

    @Test
    fun `节流窗口内不重复问序号`() {
        val backend = FakeBackend().apply { seq = 1 }
        val (channel, sink) = wire(backend)
        channel.poll(1000)
        backend.seq = 2
        channel.poll(1050) // 50ms < 200ms：这一拍不问
        assertTrue(sink.sent.isEmpty())
        channel.poll(1300)
        assertEquals(1, sink.sent.size)
    }

    @Test
    fun `迟到的旧通知被丢弃`() {
        val (channel, _) = wire(FakeBackend())
        channel.onNotice(ClipboardMsg.Notice(seq = 5, formats = listOf(ClipboardMsg.Format.TEXT)))
        channel.onNotice(ClipboardMsg.Notice(seq = 3, formats = emptyList()))
        assertEquals(5L, channel.remoteNotice()!!.seq)
    }

    @Test
    fun `seq 对不上回 CLIPBOARD_STALE，不给最新内容`() {
        val backend = FakeBackend().apply { seq = 9 }
        val (channel, sink) = wire(backend)
        channel.onGet(ClipboardMsg.Get(seq = 3, format = ClipboardMsg.Format.TEXT))
        assertEquals(1, sink.sent.size)
        val data = ClipboardMsg.parseData(parse(sink.sent[0]))!!
        assertEquals("CLIPBOARD_STALE", data.errorCode)
        assertTrue(data.text.isEmpty())
    }

    @Test
    fun `文本按块发完，最后一块 is_final`() {
        val backend = FakeBackend().apply {
            seq = 1
            text = "汉".repeat(ClipboardMsg.CHUNK_BYTES / 3 + 50)
        }
        val (channel, sink) = wire(backend)
        channel.onGet(ClipboardMsg.Get(seq = 1, format = ClipboardMsg.Format.TEXT))
        assertTrue(sink.sent.size > 1)
        val chunks = sink.sent.map { ClipboardMsg.parseData(parse(it))!! }
        assertEquals(chunks.size - 1, chunks.count { !it.isFinal })
        assertTrue(chunks.last().isFinal)
        // 偏移必须首尾相接：对端按它判"有没有丢块"。
        var expected = 0L
        for (chunk in chunks) {
            assertEquals(expected, chunk.offset)
            expected += chunk.text.toByteArray().size
        }
    }

    @Test
    fun `拼装缺口丢掉整份并回一条失败`() {
        val (channel, sink) = wire(FakeBackend())
        channel.onData(
            ClipboardMsg.Data(
                seq = 1, format = ClipboardMsg.Format.TEXT, offset = 0, total = 10,
                isFinal = false, text = "hello",
            ),
        )
        channel.onData(
            ClipboardMsg.Data(
                seq = 1, format = ClipboardMsg.Format.TEXT, offset = 8, total = 10,
                isFinal = true, text = "xx",
            ),
        )
        assertEquals(1, sink.assembled.size)
        assertEquals("CLIPBOARD_UNAVAILABLE", sink.assembled[0].errorCode)
    }

    @Test
    fun `完整分块拼回一份内容`() {
        val (channel, sink) = wire(FakeBackend())
        channel.onData(
            ClipboardMsg.Data(
                seq = 1, format = ClipboardMsg.Format.TEXT, offset = 0, total = 10,
                isFinal = false, text = "hello",
            ),
        )
        channel.onData(
            ClipboardMsg.Data(
                seq = 1, format = ClipboardMsg.Format.TEXT, offset = 5, total = 10,
                isFinal = true, text = "world",
            ),
        )
        assertEquals(1, sink.assembled.size)
        assertEquals("helloworld", sink.assembled[0].text)
        assertTrue(sink.assembled[0].errorCode.isEmpty())
    }

    @Test
    fun `写本机剪贴板之后不会把自己的内容推回对端`() {
        val backend = FakeBackend().apply { seq = 1 }
        val (channel, sink) = wire(backend)
        channel.poll(1000) // 建立基线
        val applied = channel.applyLocal(
            ClipboardMsg.Data(
                seq = 1, format = ClipboardMsg.Format.TEXT, offset = 0, total = 5,
                isFinal = true, text = "hello",
            ),
        )
        assertTrue(applied)
        assertEquals(1, backend.writes)
        // 写完之后序号前进了，但 poll 不该把它当成"用户复制了新东西"再推一次。
        channel.poll(2000)
        assertTrue(sink.sent.isEmpty())
    }

    @Test
    fun `没有后端时请求回 CLIPBOARD_UNAVAILABLE`() {
        val (channel, sink) = wire(null)
        channel.onGet(ClipboardMsg.Get(seq = 1, format = ClipboardMsg.Format.TEXT))
        assertEquals(1, sink.sent.size)
        assertEquals("CLIPBOARD_UNAVAILABLE", ClipboardMsg.parseData(parse(sink.sent[0]))!!.errorCode)
        assertFalse(channel.applyLocal(ClipboardMsg.Data(1, ClipboardMsg.Format.TEXT, 0, 0, true)))
    }
}
