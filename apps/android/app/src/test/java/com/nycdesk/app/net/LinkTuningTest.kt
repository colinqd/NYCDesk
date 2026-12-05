package com.nycdesk.app.net

import org.junit.Assert.assertTrue
import org.junit.Test
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.ServerSocket
import java.net.Socket

/**
 * 会话 TCP 的收发缓冲（NYCD-157 的启动时延改动之一）。
 *
 * 为什么在 JVM 里测一个内核参数：这条改动唯一能在这里证明的是「我们**请求**了一个装得下一颗
 * IDR 的窗口，而且请求不抛异常」。真机上它到底把首帧提前了多少，取决于路径 RTT 与内核
 * `rmem_max`，那是 DEFERRED（本线程不碰手机）。
 *
 * 侧效验：在真实 socket 上读回的值必须**大于**未调优 socket 的默认值 —— 否则
 * `LinkTuning.apply` 可能是个空操作而测试照样绿（"没有坏东西"必须配"好东西存在"）。
 */
class LinkTuningTest {

    @Test
    fun `调优后的接收缓冲装得下一颗 120 KB 的 IDR，且大于默认值`() {
        ServerSocket(0, 8, InetAddress.getByName("127.0.0.1")).use { server ->
            val plain = Socket()
            val tuned = Socket()
            try {
                LinkTuning.apply(tuned)
                plain.connect(InetSocketAddress(InetAddress.getByName("127.0.0.1"), server.localPort), 5_000)
                tuned.connect(InetSocketAddress(InetAddress.getByName("127.0.0.1"), server.localPort), 5_000)
                val defaultBytes = plain.receiveBufferSize
                val tunedBytes = tuned.receiveBufferSize
                assertTrue(
                    "调优后必须装得下现场那颗关键帧（119689 B）：实际 $tunedBytes B",
                    tunedBytes >= LinkTuning.SOCKET_BUFFER_BYTES / 2,
                )
                assertTrue(
                    "调优必须是有效果的，不是空操作：默认 $defaultBytes B → 调优后 $tunedBytes B",
                    tunedBytes > defaultBytes,
                )
            } finally {
                runCatching { plain.close() }
                runCatching { tuned.close() }
            }
        }
    }
}
