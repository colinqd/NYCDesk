package com.nycdesk.app.net.host

import kotlin.concurrent.withLock

/**
 * 被控会话的**有界**帧队列：采集/编码线程把帧放进来，网络写线程取走。
 *
 * 为什么必须有界：编码器在手机上一个关键帧可能就是几十到两百 KB，而网络可能只跑
 * 几十 KB/s。无界队列会把"网络慢"变成"内存涨"，并且延迟会一路累积到用户以为卡死。
 * 有界队列的处置必须明确——这里的规则与桌面宿主一致：
 *
 * - 队列满时，**非关键帧直接丢**（丢的是过时的画面，下一帧马上到）；
 * - 队列满时来了**关键帧**，先清空队列再放它（关键帧之后的帧没有它无法解码，
 *   保关键帧比保"旧画面"重要）；
 * - 丢弃全部计数，`HostSession` 把它暴露给诊断。
 */
internal class HostFrameQueue(private val capacity: Int = 8) {

    private val lock = java.util.concurrent.locks.ReentrantLock()
    private val notEmpty = lock.newCondition()
    private val items = ArrayDeque<EncodedFrame>()

    @Volatile
    private var closed = false

    var dropped: Long = 0L
        private set

    var maxDepth: Int = 0
        private set

    val depth: Int get() = lock.withLock { items.size }

    /**
     * 放一帧。返回 true = 已入队（或关键帧替换了队列），false = 被丢弃/队列已关闭。
     * 调用方可以是任意线程（编码线程）。
     */
    fun offer(frame: EncodedFrame): Boolean {
        lock.withLock {
            if (closed) return false
            if (items.size >= capacity) {
                if (!frame.keyframe) {
                    dropped++
                    return false
                }
                dropped += items.size
                items.clear()
            }
            items.addLast(frame)
            if (items.size > maxDepth) maxDepth = items.size
            notEmpty.signal()
            return true
        }
    }

    /** 取一帧；[timeoutMs] 内没有则返回 null（写线程据此检查停止标志）。 */
    fun take(timeoutMs: Long): EncodedFrame? {
        lock.withLock {
            if (items.isEmpty() && !closed) {
                try {
                    notEmpty.await(timeoutMs, java.util.concurrent.TimeUnit.MILLISECONDS)
                } catch (_: InterruptedException) {
                    Thread.currentThread().interrupt()
                    return null
                }
            }
            return items.removeFirstOrNull()
        }
    }

    fun close() {
        lock.withLock {
            closed = true
            items.clear()
            notEmpty.signalAll()
        }
    }

    val isClosed: Boolean get() = closed
}
