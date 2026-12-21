package com.nycdesk.app.net

import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.ConcurrentLinkedQueue
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/**
 * `UdpStream` 的**并发契约**：这条流被两条线程同时用（F7）。
 *
 * 现场（2026-12-21，.7 首连）：走 `session.start link=udp` 之后客户端立刻
 * `session read loop died: ConcurrentModificationException`，栈顶 `UdpStream.handleAck`
 * 的 `iterator.remove()` —— 会话读循环正在迭代 `inflight`（TreeMap），写路径同时在
 * `sendSegments` 里往里插。读循环一死，宿主 `serve_session_end`，用户看到「会话断开」。
 * 直连走 TCP，没有这一层，所以不受影响。
 *
 * 为什么这条用例必须用**两条真线程**：单线程调用序列永远构造不出「迭代中插入」——
 * 那正是这个缺陷能活到真机的原因。
 *
 * 夹具是「只回确认」的 io：每收到一片带载荷的片，就回一条「确认到这一片之后」的纯确认包。
 * 于是 ack 路径**每次都会走 `iterator.remove()` 的整段循环**（要删掉 inflight 里所有已确认的片），
 * 而写路径同时在插 —— 两条线程一撞就红。不靠"发包够多总有一次撞上"的运气。
 */
class UdpStreamConcurrencyTest {

    private companion object {
        const val TICKET = 0x5EEDL
    }

    /**
     * 只回确认的 io。
     *
     * 队列**必须有界**（满了就丢，真实 UDP 就是这样）：无上限时，读线程被饿住的那几秒里
     * 写线程每轮最多发 32 片 × 1200 字节，几千轮能堆到上百 MB —— 测试 JVM 只有 512m
     * （`apps/android/app/build.gradle` 的 `maxHeapSize`），慢机器上会 OOM 而不是报并发问题。
     */
    private class AckIo(capacity: Int = 4096) : UdpIo {
        private val queue = ArrayBlockingQueue<UdpIo.Datagram>(capacity)

        override fun send(datagram: ByteArray, host: String, port: Int) {
            val header = P2pWire.decodeStreamHeader(datagram) ?: return
            // 纯确认包（零载荷）不回：回了就是自己确认自己，inflight 永远空，测不到删除路径。
            if (datagram.size <= P2pWire.STREAM_HEADER_BYTES) return
            val reply = P2pWire.encodeStreamHeader(TICKET, 0, header.seq + 1, 0)
            queue.offer(UdpIo.Datagram(reply, reply.size, host, port))
        }

        override fun receive(timeoutMs: Int): UdpIo.Datagram? = queue.poll()
    }

    private fun stream(io: UdpIo) = UdpStream(
        io = io,
        peer = PunchAddress("127.0.0.1", 9),
        ticket = TICKET,
        config = UdpStreamConfig(),
    )

    @Test
    fun `发送与 ack 并发跑，inflight 不许被两条线程同时改`() {
        val stream = stream(AckIo())
        val failures = ConcurrentLinkedQueue<Throwable>()
        val start = CountDownLatch(1)
        val iterations = 4_000

        val writer = Thread {
            start.await()
            try {
                repeat(iterations) { stream.write(ByteArray(64)) }
            } catch (t: Throwable) {
                failures.add(t)
            }
        }
        val reader = Thread {
            start.await()
            try {
                repeat(iterations) {
                    stream.pump(0)
                    // 顺手取走已交付的字节：不取的话 rxBytes 会一直长，trimToSize 变成 O(n²)。
                    stream.read()
                }
            } catch (t: Throwable) {
                failures.add(t)
            }
        }
        writer.isDaemon = true
        reader.isDaemon = true
        writer.start()
        reader.start()
        start.countDown()
        writer.join(TimeUnit.SECONDS.toMillis(60))
        reader.join(TimeUnit.SECONDS.toMillis(60))

        assertTrue("写线程 60 秒内没有收工（死锁？）", !writer.isAlive)
        assertTrue("读线程 60 秒内没有收工（死锁？）", !reader.isAlive)
        val first = failures.firstOrNull()
        assertNull(
            "两条线程同时改 inflight：${first?.javaClass?.simpleName}: ${first?.message}",
            first,
        )
    }

    @Test
    fun `并发下窗口与统计仍然自洽`() {
        // 锁只解决"不崩"，这条钉的是"不崩之后账还对"：在途片数不许超过窗口，
        // 序号只增不减（并发插入/删除把 TreeMap 弄坏时这两个数会先乱）。
        val stream = stream(AckIo())
        val start = CountDownLatch(1)
        val writer = Thread {
            start.await()
            repeat(2_000) { stream.write(ByteArray(64)) }
        }
        val reader = Thread {
            start.await()
            repeat(2_000) {
                stream.pump(0)
                stream.read()
            }
        }
        writer.isDaemon = true
        reader.isDaemon = true
        writer.start()
        reader.start()
        start.countDown()
        writer.join(TimeUnit.SECONDS.toMillis(60))
        reader.join(TimeUnit.SECONDS.toMillis(60))

        val stats = stream.stats
        assertTrue(
            "在途片数不许超过窗口：${stats.txUnacked} > ${stats.cwndSegments}",
            stats.txUnacked <= stats.cwndSegments,
        )
        assertTrue("发出去的片数必须为正：${stats.segmentsSent}", stats.segmentsSent > 0)
        assertTrue("确认必须真的发生过：${stats.segmentsReceived}", stats.segmentsReceived > 0)
    }
}
