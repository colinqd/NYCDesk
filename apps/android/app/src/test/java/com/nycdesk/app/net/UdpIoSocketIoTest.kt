package com.nycdesk.app.net

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicReference

/**
 * `UdpIo.SocketIo` 的收包契约：`receive(0)` 必须**立刻返回**。
 *
 * 为什么这条要用真 socket：脚本化的假 io 天然把 0 当成「没有包」，于是实现里
 * `setSoTimeout(0)`（Java 语义 = 无限等待）在单测里永远看不出来 —— 夹具与实现错在同一个
 * 假设上，正是 CREW 记过的那类假绿。
 *
 * 现场（2026-12-21，F5）：宿主 08:52:29.414 宣布 `p2p_path=udp_punched`（rounds=8
 * probe_tx=16），客户端 08:52:34.677 却报 `punch_deadline` 回落直连。客户端打洞循环抽完
 * 对端最后一条探测后卡在 `receive(0)` 里，自己的 3 秒截止一次都没被检查，一直等到外层
 * 8 秒总预算判死。宿主 `probe_rx=1`（整场只收到 1 个探测）就是这条的直接后果：循环卡住时
 * 不再按 150ms 发包。
 */
class UdpIoSocketIoTest {

    private fun loopback(): DatagramSocket =
        DatagramSocket(0, InetAddress.getByName("127.0.0.1"))

    @Test
    fun `receive(0) 不阻塞——没有包时立刻返回 null`() {
        val socket = loopback()
        val io = UdpIo.SocketIo(socket)
        val result = AtomicReference<UdpIo.Datagram?>(null)
        val done = CountDownLatch(1)
        val worker = Thread {
            try {
                result.set(io.receive(0))
            } catch (_: Exception) {
                // 断言失败时主线程会关掉 socket 把这里解开：异常不是被测对象。
            } finally {
                done.countDown()
            }
        }
        worker.isDaemon = true
        worker.start()
        val returned = done.await(2, TimeUnit.SECONDS)
        // 卡住的实现要能收工：关 socket 会让阻塞中的 receive 抛异常退出。
        socket.close()
        assertTrue(
            "receive(0) 必须立刻返回：Java 的 setSoTimeout(0) 是无限等待，照抄它会让收包循环" +
                "在最后一条包之后永久卡住（F5 现场）",
            returned,
        )
        assertNull(result.get())
    }

    @Test
    fun `receive(0) 仍然把已经排队的包交出来`() {
        val receiver = loopback()
        val sender = loopback()
        val io = UdpIo.SocketIo(receiver)
        val payload = byteArrayOf(1, 2, 3, 4)
        sender.send(
            DatagramPacket(payload, payload.size, InetAddress.getByName("127.0.0.1"), receiver.localPort),
        )
        // 给内核一点时间把包放进接收队列（loopback 上通常已经是同步的）。
        var got: UdpIo.Datagram? = null
        val deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(2)
        while (got == null && System.nanoTime() < deadline) {
            got = io.receive(0)
        }
        sender.close()
        receiver.close()
        assertTrue("排队的包必须被交出来（否则「抽干」就成了「丢包」）", got != null)
        assertArrayEquals(payload, got!!.bytes.copyOf(got.length))
    }

    @Test
    fun `receive(20) 按超时返回 null，不是立刻也不是永远`() {
        val socket = loopback()
        val io = UdpIo.SocketIo(socket)
        val started = System.nanoTime()
        val got = io.receive(20)
        val elapsedMs = TimeUnit.NANOSECONDS.toMillis(System.nanoTime() - started)
        socket.close()
        assertNull(got)
        assertTrue("20ms 的等待要真的等（实测 ${elapsedMs}ms）", elapsedMs >= 10)
        assertTrue("但不许超过一个数量级（实测 ${elapsedMs}ms）", elapsedMs < 500)
    }

    @Test
    fun `localPort 交出真实绑定端口——打洞端点必须带上它`() {
        val socket = loopback()
        val bound = socket.localPort
        val io = UdpIo.SocketIo(socket)
        val port = io.localPort()
        socket.close()
        assertEquals("绑定端口要原样交出来（对端靠它先出手）", bound, port)
        assertTrue("端口必须有效：$port", port != null && port > 0)
    }
}
