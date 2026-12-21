package com.nycdesk.app.net

import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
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
 * 那正是这个缺陷能活到真机的原因。夹具是回环 io（发出去的包原样当成收到的包），
 * 于是 ack 路径真的会删、发送路径真的会插，两条线程一撞就红。
 */
class UdpStreamConcurrencyTest {

    /** 回环 io：`send` 的包原样进收包队列。序号/确认位图都由生产代码自己算，夹具不猜。 */
    private class EchoIo : UdpIo {
        private val queue = ConcurrentLinkedQueue<UdpIo.Datagram>()

        override fun send(datagram: ByteArray, host: String, port: Int) {
            queue.add(UdpIo.Datagram(datagram, datagram.size, host, port))
        }

        override fun receive(timeoutMs: Int): UdpIo.Datagram? = queue.poll()
    }

    @Test
    fun `发送与 ack 并发跑，inflight 不许被两条线程同时改`() {
        val stream = UdpStream(
            io = EchoIo(),
            peer = PunchAddress("127.0.0.1", 9),
            ticket = 0x5EEDL,
            config = UdpStreamConfig(),
        )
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
        val stream = UdpStream(
            io = EchoIo(),
            peer = PunchAddress("127.0.0.1", 9),
            ticket = 0x5EEDL,
            config = UdpStreamConfig(),
        )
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
        assertTrue("在途片数不许超过窗口：${stats.txUnacked} > ${stats.cwndSegments}",
            stats.txUnacked <= stats.cwndSegments)
        assertTrue("收到的片数必须为正：${stats.segmentsReceived}", stats.segmentsReceived > 0)
        assertTrue("发出去的片数必须为正：${stats.segmentsSent}", stats.segmentsSent > 0)
        assertTrue("序号必须单调前进：${stats.rxWaitingFor}", stats.rxWaitingFor > 0)
    }
}
