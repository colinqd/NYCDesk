package com.nycdesk.app.net

import com.nycdesk.app.protocol.ClipboardMsg
import com.nycdesk.app.support.MainActivitySource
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
        val backend = FakeClipboardBackend().apply { seq = 42 }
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
        val backend = FakeClipboardBackend().apply { seq = 1 }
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
        val (channel, _) = wire(FakeClipboardBackend())
        channel.onNotice(ClipboardMsg.Notice(seq = 5, formats = listOf(ClipboardMsg.Format.TEXT)))
        channel.onNotice(ClipboardMsg.Notice(seq = 3, formats = emptyList()))
        assertEquals(5L, channel.remoteNotice()!!.seq)
    }

    @Test
    fun `seq 对不上回 CLIPBOARD_STALE，不给最新内容`() {
        val backend = FakeClipboardBackend().apply { seq = 9 }
        val (channel, sink) = wire(backend)
        channel.onGet(ClipboardMsg.Get(seq = 3, format = ClipboardMsg.Format.TEXT))
        assertEquals(1, sink.sent.size)
        val data = ClipboardMsg.parseData(parse(sink.sent[0]))!!
        assertEquals("CLIPBOARD_STALE", data.errorCode)
        assertTrue(data.text.isEmpty())
    }

    @Test
    fun `文本按块发完，最后一块 is_final`() {
        val backend = FakeClipboardBackend().apply {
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
        val (channel, sink) = wire(FakeClipboardBackend())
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
        val (channel, sink) = wire(FakeClipboardBackend())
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
        val backend = FakeClipboardBackend().apply { seq = 1 }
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

    /**
     * F-06：真实 Android 的监听回调是主线程异步投递 —— 写后立刻读序号还是旧值。
     *
     * 旧单测的假后端在 `write()` 里同步 `seq += 1`，把回声坑藏住了：真机上回调晚到、
     * 序号前进一次，下一拍 poll 就把远端内容当成「用户新复制」推回对端。
     */
    @Test
    fun `异步推进序号的剪贴板后端写完后不会把远端内容推回对端`() {
        val backend = FakeClipboardBackend().apply {
            seq = 1
            asyncWrite = true
        }
        val (channel, sink) = wire(backend)
        channel.poll(1000) // 建立基线
        assertTrue(
            channel.applyLocal(
                ClipboardMsg.Data(
                    seq = 1, format = ClipboardMsg.Format.TEXT, offset = 0, total = 5,
                    isFinal = true, text = "hello",
                ),
            ),
        )
        // 写后立刻 poll：序号还没变，不推。
        channel.poll(1300)
        assertTrue(sink.sent.isEmpty())
        // 系统异步回调到达、序号前进：这是回声，仍然不许推。
        backend.deliverPrimaryClipChanged()
        channel.poll(1600)
        assertTrue("写本机剪贴板触发的异步序号前进不许被当成用户复制", sink.sent.isEmpty())
        // 反向证据：用户真的复制了新内容，必须照常推。
        backend.seq += 1
        channel.poll(1900)
        assertEquals("用户新复制的内容必须照常推给对端", 1, sink.sent.size)
    }

    @Test
    fun `close 会摘掉后端监听器`() {
        val backend = FakeClipboardBackend()
        val (channel, _) = wire(backend)
        channel.close()
        assertTrue("会话结束必须 close 后端（Android 监听器持有 Activity）", backend.closed)
    }

    /**
     * F-06 的接线：会话收尾必须停 poller、摘监听器、清引用。
     *
     * 为什么读源码：`MainActivity` 建不出 JVM 单测（会起 socket/前台服务），而这三处
     * 漏掉任何一处都是「单测全绿、真机每场会话泄漏一个监听器 + 一条空转线程」。
     */
    @Test
    fun `Android 客户端剪贴板默认开启：会话建立无条件挂载，无开关`() {
        val clipboardFiles = MainActivitySource.textOf("MainActivityClipboardFiles.kt")
        val attach = MainActivitySource.sectionIn(
            clipboardFiles,
            "internal fun MainActivity.attachFileTransfer(",
            "internal fun MainActivity.attachClipboard(",
        )
        assertTrue("会话建立必须无条件挂载剪贴板", attach.contains("attachClipboard(client)"))
        assertFalse("剪贴板不设启用开关", attach.contains("allowClipboard"))
        assertFalse("剪贴板不设启用开关", attach.contains("clipboardEnabled"))
    }

    @Test
    fun `会话收尾会摘掉剪贴板监听器并停轮询线程`() {
        val clipboardFiles = MainActivitySource.textOf("MainActivityClipboardFiles.kt")
        val attach = MainActivitySource.sectionIn(
            clipboardFiles,
            "internal fun MainActivity.attachClipboard(",
            "internal fun MainActivity.detachClipboard(",
        )
        assertTrue("attachClipboard 必须先摘掉上一场的监听器", attach.contains("detachClipboard()"))
        val detach = MainActivitySource.sectionIn(
            clipboardFiles,
            "internal fun MainActivity.detachClipboard(",
            "internal fun MainActivity.onClipboardAssembled(",
        )
        assertTrue("必须 interrupt 轮询线程", detach.contains("poller?.interrupt()"))
        assertTrue("必须 join 轮询线程", detach.contains("poller.join("))
        assertTrue("必须 close 通道（摘掉系统监听器）", detach.contains("channel?.close()"))
        val session = MainActivitySource.textOf("MainActivitySession.kt")
        val close = MainActivitySource.sectionIn(
            session,
            "internal fun MainActivity.closeSessionResources()",
            "internal fun MainActivity.sessionDropped(",
        )
        assertTrue("断线/断开必须摘掉剪贴板通道", close.contains("detachClipboard()"))
        val destroy = MainActivitySource.section("override fun onDestroy()", "internal fun isCameraCanvasInitialized(")
        assertTrue("Activity 销毁必须摘掉剪贴板监听器", destroy.contains("detachClipboard()"))
    }

    @Test
    fun `total 超过文本上限立刻回 CLIPBOARD_TOO_LARGE 并丢弃拼装`() {
        val (channel, sink) = wire(FakeClipboardBackend())
        channel.onData(
            ClipboardMsg.Data(
                seq = 1, format = ClipboardMsg.Format.TEXT, offset = 0,
                total = ClipboardMsg.MAX_TEXT_BYTES.toLong() + 1,
                isFinal = false, text = "x",
            ),
        )
        assertEquals(1, sink.assembled.size)
        assertEquals("CLIPBOARD_TOO_LARGE", sink.assembled[0].errorCode)
        // 超限之后拼装状态必须清掉：后面再来一块合法内容不能接着拼出半份坏数据。
        channel.onData(
            ClipboardMsg.Data(
                seq = 1, format = ClipboardMsg.Format.TEXT, offset = 0, total = 5,
                isFinal = true, text = "hello",
            ),
        )
        assertEquals(2, sink.assembled.size)
        assertEquals("hello", sink.assembled[1].text)
    }

    @Test
    fun `图片 total 超过上限回 CLIPBOARD_TOO_LARGE`() {
        val (channel, sink) = wire(FakeClipboardBackend())
        channel.onData(
            ClipboardMsg.Data(
                seq = 1, format = ClipboardMsg.Format.PNG, offset = 0,
                total = ClipboardMsg.MAX_IMAGE_BYTES.toLong() + 1,
                isFinal = false, bytes = ByteArray(4),
            ),
        )
        assertEquals("CLIPBOARD_TOO_LARGE", sink.assembled.single().errorCode)
    }

    @Test
    fun `块越过声明的 total 时回 CLIPBOARD_UNAVAILABLE`() {
        val (channel, sink) = wire(FakeClipboardBackend())
        channel.onData(
            ClipboardMsg.Data(
                seq = 1, format = ClipboardMsg.Format.TEXT, offset = 0, total = 3,
                isFinal = true, text = "hello",
            ),
        )
        assertEquals("CLIPBOARD_UNAVAILABLE", sink.assembled.single().errorCode)
    }

    @Test
    fun `total 中途变化回 CLIPBOARD_UNAVAILABLE`() {
        val (channel, sink) = wire(FakeClipboardBackend())
        channel.onData(
            ClipboardMsg.Data(
                seq = 1, format = ClipboardMsg.Format.TEXT, offset = 0, total = 10,
                isFinal = false, text = "hello",
            ),
        )
        channel.onData(
            ClipboardMsg.Data(
                seq = 1, format = ClipboardMsg.Format.TEXT, offset = 5, total = 20,
                isFinal = true, text = "world",
            ),
        )
        assertEquals("CLIPBOARD_UNAVAILABLE", sink.assembled.single().errorCode)
    }

    @Test
    fun `is_final 时没收齐 total 回 CLIPBOARD_UNAVAILABLE`() {
        val (channel, sink) = wire(FakeClipboardBackend())
        channel.onData(
            ClipboardMsg.Data(
                seq = 1, format = ClipboardMsg.Format.TEXT, offset = 0, total = 10,
                isFinal = true, text = "hello",
            ),
        )
        assertEquals("CLIPBOARD_UNAVAILABLE", sink.assembled.single().errorCode)
    }

    @Test
    fun `文件剪贴板超过条数上限回 CLIPBOARD_TOO_LARGE`() {
        val (channel, sink) = wire(FakeClipboardBackend())
        channel.onData(
            ClipboardMsg.Data(
                seq = 1, format = ClipboardMsg.Format.FILES, offset = 0, total = 0,
                isFinal = true,
                files = List(ClipboardMsg.MAX_FILES + 1) { "f$it" },
            ),
        )
        assertEquals("CLIPBOARD_TOO_LARGE", sink.assembled.single().errorCode)
    }

    @Test
    fun `没有后端时请求回 CLIPBOARD_UNAVAILABLE`() {
        val (channel, sink) = wire(null)
        channel.onGet(ClipboardMsg.Get(seq = 1, format = ClipboardMsg.Format.TEXT))
        assertEquals(1, sink.sent.size)
        assertEquals("CLIPBOARD_UNAVAILABLE", ClipboardMsg.parseData(parse(sink.sent[0]))!!.errorCode)
        assertFalse(channel.applyLocal(ClipboardMsg.Data(1, ClipboardMsg.Format.TEXT, 0, 0, true)))
    }

    /**
     * 「粘贴远端剪贴板」必须真的构造出一条 `clipboard_get`。
     *
     * 这条钉的是 2026-12-22 真机上的缺陷：`ClipboardChannel` 只有应答方向（`onGet`），
     * 没有任何方法会**发**请求 —— 于是电脑改了剪贴板，手机能收到通知、能显示
     * 「远端剪贴板：文本 22 字节」，却永远拿不到那 22 字节。
     *
     * 判据是 seq 与 format 都对：只断言"发了一条消息"会被"发了一条 seq=0 的请求"满足，
     * 而对端对 seq=0 只会回 `CLIPBOARD_STALE` —— 用户看到的是"剪贴板坏了"。
     */
    @Test
    fun `pasteRemote 真的构造出一条 clipboard_get，seq 与 format 都对`() {
        val (channel, sink) = wire(FakeClipboardBackend())
        channel.onNotice(ClipboardMsg.Notice(seq = 7, formats = listOf(ClipboardMsg.Format.TEXT)))
        assertTrue(channel.pasteRemote())
        assertEquals(1, sink.sent.size)
        val body = parse(sink.sent[0])
        assertEquals(ClipboardMsg.CLIPBOARD_GET, ClipboardMsg.classify(body))
        val get = ClipboardMsg.parseGet(body)!!
        assertEquals("seq 必须是对端公告的那一版，不是 0", 7L, get.seq)
        assertEquals(ClipboardMsg.Format.TEXT, get.format)
    }

    @Test
    fun `没有远端公告时 pasteRemote 一条都不发`() {
        val (channel, sink) = wire(FakeClipboardBackend())
        assertFalse(channel.pasteRemote())
        assertTrue("没有公告就没有 seq，发出去只会换来 CLIPBOARD_STALE", sink.sent.isEmpty())
    }

    /**
     * 挑格式的顺序是产品决定：文本优先，其次 PNG，再 DIB；一个都没有就不发。
     *
     * 为什么顺序重要：Windows 复制一段带图的富文本会同时公告 TEXT 和 DIB，而「粘贴」
     * 只能挑一个。挑错了用户拿到的是图不是字，而界面上没有任何地方能解释这件事。
     */
    @Test
    fun `pasteRemote 挑格式：文本优先，其次 PNG，再 DIB，一个都没有就不发`() {
        val (channel, sink) = wire(FakeClipboardBackend())
        channel.onNotice(
            ClipboardMsg.Notice(
                seq = 1, formats = listOf(ClipboardMsg.Format.DIB, ClipboardMsg.Format.TEXT),
            ),
        )
        assertTrue(channel.pasteRemote())
        assertEquals(ClipboardMsg.Format.TEXT, ClipboardMsg.parseGet(parse(sink.sent[0]))!!.format)

        channel.onNotice(
            ClipboardMsg.Notice(
                seq = 2, formats = listOf(ClipboardMsg.Format.DIB, ClipboardMsg.Format.PNG),
            ),
        )
        assertTrue(channel.pasteRemote())
        assertEquals(ClipboardMsg.Format.PNG, ClipboardMsg.parseGet(parse(sink.sent[1]))!!.format)

        channel.onNotice(ClipboardMsg.Notice(seq = 3, formats = listOf(ClipboardMsg.Format.DIB)))
        assertTrue(channel.pasteRemote())
        assertEquals(ClipboardMsg.Format.DIB, ClipboardMsg.parseGet(parse(sink.sent[2]))!!.format)

        // 只有 FILES（Android 上如实不支持）：不发 —— 让界面说"远端剪贴板里没有可粘贴的内容"，
        // 比让对端回一条错误码再翻译成人话少一跳。
        channel.onNotice(ClipboardMsg.Notice(seq = 4, formats = listOf(ClipboardMsg.Format.FILES)))
        assertFalse(channel.pasteRemote())
        assertEquals(3, sink.sent.size)
    }

    /**
     * 拼好的内容必须能真的写进本机剪贴板，且字节数与 `total` 一致。
     *
     * 这条补的是另一半：`onData` 只负责拼装，`applyLocal` 才是"写进剪贴板"。
     * 2026-12-22 之前 `MainActivity` 的 `onAssembled` 只画状态行、不调 `applyLocal` ——
     * 内容就算到了，用户也粘贴不出来，而界面上看起来一切正常。
     */
    @Test
    fun `拼好的内容写进本机剪贴板，字节数与 total 一致`() {
        val backend = FakeClipboardBackend().apply { seq = 1 }
        val (channel, sink) = wire(backend)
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
        val assembled = sink.assembled.single()
        assertEquals(10L, assembled.total)
        assertTrue("拼好的内容必须写得进本机剪贴板", channel.applyLocal(assembled))
        assertEquals(1, backend.writes)
    }
}
