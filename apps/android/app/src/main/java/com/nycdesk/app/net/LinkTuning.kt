package com.nycdesk.app.net

import java.net.Socket
import java.net.SocketException

/**
 * 会话 TCP 的收发缓冲：长肥管道上第一颗 IDR 不该被接收窗切成两段。
 *
 * 为什么需要它（2026-12-05 现场，NYCD-157）：中继路径 RTT 869 ms，宿主发出的一颗
 * `video_keyframe bytes=119689` 在途 8.4 秒。那 120 KB 里有一段时间不是"链路慢"，而是
 * **一个窗口装不下**：内核初始接收窗是 64 KiB 量级（`tcp_rmem` 的默认值，自动调优要
 * 很多个往返、在稳定传输里才把它长起来），120 KiB 因此要等窗口开两次、多一个 RTT
 * ——在 869 ms 的链路上就是 0.87 秒，而 2 ms 的局域网链路上根本看不出来。
 *
 * 为什么在 connect **之前**设：接收窗与窗口扩大因子在握手时协商，连上之后再设只影响
 * 之后的内核行为，第一次窗口广告已经发出去了。
 *
 * 设不上不算失败（有些平台不认这个大值，内核会夹到 `rmem_max`）：这里是**尽力而为**，
 * 返回值只用来让调用方留一行日志，不参与任何判定。
 */
object LinkTuning {

    /**
     * 1 MiB：一颗 4K/1080p 的 IDR 是 40–175 KB（现场读数 119689 B），再加一段帧队列余量，
     * 一个窗口就能把"重新对齐画面"那一下装进去。
     */
    const val SOCKET_BUFFER_BYTES = 1 shl 20

    /** 返回 true = 请求的值被接受（内核可以再往上调，也可能夹到上限，那不算失败）。 */
    fun apply(socket: Socket): Boolean = try {
        socket.receiveBufferSize = SOCKET_BUFFER_BYTES
        socket.sendBufferSize = SOCKET_BUFFER_BYTES
        true
    } catch (_: SocketException) {
        false
    } catch (_: IllegalArgumentException) {
        false
    }
}
