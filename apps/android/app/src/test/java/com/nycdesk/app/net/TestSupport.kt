package com.nycdesk.app.net

import org.junit.Assert.fail
import java.io.OutputStream
import java.util.Collections
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/**
 * 会话/写队列测试的公共夹具。
 *
 * 为什么单独一个文件（CREW 2026-12-01 的 dup 纪律）：这两段在 `SessionClientWriteThreadTest`
 * 与 `SessionFileQueueTest` 里逐字出现过一遍，受 dup 门禁的"复制粘贴"口径直接计费。
 * 抽出来之后它只算一份净增代码，而且"卡在 write 里"的语义只有一处实现 —— 两个测试对
 * "队列是怎么被顶满的"不会各自漂移。
 */

/**
 * 假输出流：记录每条帧**由哪条线程写进来**，可选在第一条帧上卡住以制造满队列。
 *
 * 卡住必须是"写线程卡在 write 里"——这正是真实场景（对端零窗口 / 链路半死）里
 * 队列被顶满的方式，只有这样才能验证队列满时的策略，而不是验证一个假想的满队列。
 */
internal class RecordingOutput(private val blockFirstWrite: Boolean = false) : OutputStream() {
    val writeThreads: MutableList<String> = Collections.synchronizedList(mutableListOf())
    val payloads: MutableList<String> = Collections.synchronizedList(mutableListOf())
    val firstWriteStarted = CountDownLatch(1)
    val releaseFirstWrite = CountDownLatch(1)

    override fun write(b: Int) = throw UnsupportedOperationException("帧必须整条写")

    override fun write(b: ByteArray, off: Int, len: Int) {
        val length = Framing.readLength(b.copyOfRange(off, off + Framing.HEADER_BYTES)).toInt()
        writeThreads += Thread.currentThread().name
        payloads += String(b, off + Framing.HEADER_BYTES, length, Charsets.UTF_8)
        if (blockFirstWrite && firstWriteStarted.count > 0L) {
            firstWriteStarted.countDown()
            releaseFirstWrite.await(5, TimeUnit.SECONDS)
        }
    }
}

/** 轮询等待；超时直接判失败并说清在等什么（不抛自己造的超时异常，免得被当成"被测对象超时"）。 */
internal fun waitUntil(what: String, timeoutMs: Long = 5_000, condition: () -> Boolean) {
    val deadline = System.currentTimeMillis() + timeoutMs
    while (System.currentTimeMillis() < deadline) {
        if (condition()) return
        Thread.sleep(10)
    }
    fail("等待超时（${timeoutMs}ms）：$what")
}

/**
 * 内存源：内容按偏移生成（`(offset + i) and 0xFF`），不占几百 MB 的堆。
 *
 * 为什么两端都按偏移算而不是存一份字节数组：100 MB 级别的用例在 CI 机器上分配给测试的
 * 堆只有 512 MB，而"内容可重现"才是断言要的性质（块偏移、CRC、续传起点都只看它）。
 */
internal class MemorySource(
    override val size: Long,
    override val name: String = "big.bin",
) : FileSource {
    var closed = false
    var reads = 0

    override fun read(offset: Long, want: Int): ByteArray {
        reads++
        if (offset >= size) return ByteArray(0)
        val n = minOf(want.toLong(), size - offset).toInt()
        return ByteArray(n) { ((offset + it) and 0xFF).toByte() }
    }

    override fun close() {
        closed = true
    }
}
