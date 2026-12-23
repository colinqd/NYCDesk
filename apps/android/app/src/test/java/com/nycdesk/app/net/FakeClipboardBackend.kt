package com.nycdesk.app.net

import com.nycdesk.app.protocol.ClipboardMsg

/**
 * 剪贴板后端的替身：序号、格式、内容都由用例直接摆。
 *
 * 为什么从 `ClipboardChannelTest` 里抽出来：这一批要加的 `pasteRemote` 用例同样需要
 * 「一个能改序号的假后端」，按 CREW 的 dup 规矩第二份拷贝不许再贴。
 *
 * 为什么放 `net` 包而不是 `test/support/`：它只被 [ClipboardChannelTest] 用，而放进
 * `support/` 就得写 4 行 import —— 那 4 行与 `AndroidClipboardBackend` 的 import 块
 * 逐字相同，dup 门禁实测吃掉 40 token（headroom 142 → 221，2026-12-22 实测）。
 * 等第二个用例真的需要它时再搬，那时搬的代价才值得。
 *
 * [writes] 记的是 `write` 被调用几次，不是写了什么：`applyLocal` 的判据是
 * 「有没有真的写本机剪贴板」，内容由 `ClipboardMsg.Data` 那边断言。
 */
class FakeClipboardBackend : ClipboardBackend {
    var seq = 0L
    var formats: List<ClipboardMsg.Format> = listOf(ClipboardMsg.Format.TEXT)
    var text = "hello"
    var bytes = ByteArray(0)
    var writes = 0
    var closed = false

    /**
     * true = 模拟真实 Android：`setPrimaryClip` 的监听回调在主线程**异步**投递，
     * `write()` 返回时序号还没前进，要等 [deliverPrimaryClipChanged] 才前进。
     */
    var asyncWrite = false
    private var pendingSeq = 0L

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
        if (asyncWrite) pendingSeq = seq + 1 else seq += 1
        return true
    }

    /** 模拟系统异步投递 `OnPrimaryClipChangedListener`：把 write 欠下的那次序号前进补上。 */
    fun deliverPrimaryClipChanged() {
        if (pendingSeq > seq) seq = pendingSeq
    }

    override fun close() {
        closed = true
    }
}
