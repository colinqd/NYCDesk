package com.nycdesk.app.net

import com.nycdesk.app.protocol.ClipboardMsg
import java.util.concurrent.locks.ReentrantLock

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
 *
 * 线程纪律：宿主会话线程会读 `sequence()`/`describe()`/`read()`，测试线程会改内容并读
 * `writes`；所有跨线程访问都走同一把锁，改内容用 [setClipboard]，等首拍基线用
 * [awaitSequenceCalls]（不用固定睡眠猜时序）。
 */
class FakeClipboardBackend : ClipboardBackend {
    @Volatile var seq = 0L
    @Volatile var formats: List<ClipboardMsg.Format> = listOf(ClipboardMsg.Format.TEXT)
    @Volatile var text = "hello"
    @Volatile var bytes = ByteArray(0)
    @Volatile var writes = 0
    @Volatile var closed = false

    /**
     * true = 模拟真实 Android：`setPrimaryClip` 的监听回调在主线程**异步**投递，
     * `write()` 返回时序号还没前进，要等 [deliverPrimaryClipChanged] 才前进。
     */
    @Volatile var asyncWrite = false
    private var pendingSeq = 0L

    @Volatile var sequenceCalls = 0
        private set

    private val lock = ReentrantLock()
    private val changed = lock.newCondition()

    override fun sequence(): Long {
        lock.lock()
        try {
            val value = seq
            sequenceCalls += 1
            changed.signalAll()
            return value
        } finally {
            lock.unlock()
        }
    }

    override fun describe(): LocalClipboard {
        lock.lock()
        try {
            if (closed) return LocalClipboard(seq = seq, formats = emptyList())
            return LocalClipboard(
                seq = seq,
                formats = formats,
                textBytes = text.toByteArray().size.toLong(),
            )
        } finally {
            lock.unlock()
        }
    }

    override fun read(format: ClipboardMsg.Format): ClipboardPayload? {
        lock.lock()
        try {
            if (closed) return null
            return when (format) {
                ClipboardMsg.Format.TEXT -> ClipboardPayload(format, text = text)
                ClipboardMsg.Format.PNG, ClipboardMsg.Format.DIB -> ClipboardPayload(format, bytes = bytes)
                ClipboardMsg.Format.FILES -> null
            }
        } finally {
            lock.unlock()
        }
    }

    override fun write(payload: ClipboardPayload): Boolean {
        lock.lock()
        try {
            if (closed) return false
            writes++
            if (asyncWrite) pendingSeq = seq + 1 else seq += 1
            return true
        } finally {
            lock.unlock()
        }
    }

    /** 模拟系统异步投递 `OnPrimaryClipChangedListener`：把 write 欠下的那次序号前进补上。 */
    fun deliverPrimaryClipChanged() {
        lock.lock()
        try {
            if (pendingSeq > seq) seq = pendingSeq
        } finally {
            lock.unlock()
        }
    }

    /** 测试线程改本端剪贴板内容：与宿主读线程共用同一把锁。 */
    fun setClipboard(newSeq: Long, newText: String) {
        lock.lock()
        try {
            seq = newSeq
            text = newText
        } finally {
            lock.unlock()
        }
    }

    /** 等宿主完成至少 [count] 次 `sequence()` 调用（首拍基线/后续轮询）。 */
    fun awaitSequenceCalls(count: Int, timeoutMs: Long): Boolean {
        val deadline = System.nanoTime() + timeoutMs * 1_000_000
        lock.lock()
        try {
            while (sequenceCalls < count) {
                val remaining = deadline - System.nanoTime()
                if (remaining <= 0) return false
                changed.awaitNanos(remaining)
            }
            return true
        } finally {
            lock.unlock()
        }
    }

    override fun close() {
        lock.lock()
        try {
            closed = true
        } finally {
            lock.unlock()
        }
    }
}
