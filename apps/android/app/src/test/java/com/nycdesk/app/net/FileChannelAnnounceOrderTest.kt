package com.nycdesk.app.net

import com.nycdesk.app.protocol.FileChannelMsg
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.util.concurrent.atomic.AtomicReference

/**
 * 文件通道公告的**到达顺序**（2026-12-22 真机 P0）。
 *
 * 现场形态：宿主在 `srp_ok` 的同一毫秒把 `file_channel` 推下来，而 Android 侧
 * `client.onFileChannel` 要到 `attachFileTransfer` 才装上 —— 那是在 `connect()` 返回之后。
 * 于是公告被读线程正常识别、然后 `onFileChannel?.invoke(...)` 静默落空：**每场会话必然发生**。
 * 表现是宿主日志 `file_channel=ready` 打满、`file_channel=connected` 零次，文件字节继续走画面那条通道。
 *
 * 为什么必须有一条钉住顺序的用例：这条判据的输入是**回调装上之前发生了什么**，
 * 纯函数测不出来 —— 原来的单测直接调 `onFileChannel`，把被测的时序整个绕过去了
 * （与 NYCD-18「夹具和实现错在同一个假设上」同一种病）。
 *
 * 为什么直接喂 [SessionClient.dispatchFileManagerMessage] 而不起真 socket：被测的是
 * **分派与回调安装的先后**，不是传输层。真 socket 版本会让这个类起线程、占端口，
 * 而测试 JVM 是整轮共用的 —— 2026-12-22 实测过：带 socket 的版本会把 18 条无关的 TLS
 * 用例打成红（`HostSessionTest` 的 `await` 超时、SRP 报「握手期间通道被对端关闭」）。
 * 分派入口本身就是生产路径，绕过的只有 socket。
 *
 * **覆盖缺口（别把这条当成端到端）**：本类**不**覆盖「公告真的从 socket 到达」这一跳。
 * 而且那一跳目前**没有任何自动化用例** —— `FileChannelTransport` 的拨号、TLS 1.3、
 * `file_channel_hello` / `file_channel_ready` 握手、读线程分派，至今只经过编译与真机
 * （2026-12-22 真机验收）。本类只覆盖「公告被分派时回调装没装」，也就是真机上 4/4 场
 * 会话都踩中的那一步。**别把这里当成传输层已验。**
 */
class FileChannelAnnounceOrderTest {

    private companion object {
        const val TOKEN = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"

        fun announce(port: Int, token: String = TOKEN): String =
            """{"available":true,"port":$port,"token":"$token","expires_ms":30000,""" +
                """"max_tasks":4,"max_bytes":1048576}"""

        /** 只构造、不连接：本类要的是分派路径，不是传输层。 */
        fun client(): SessionClient = SessionClient("127.0.0.1", 1, timeoutMs = 500, pinHex = null)
    }

    /**
     * 公告先到、回调后装 —— 回调仍然必须被调用。
     *
     * 这是真机上 100% 发生的那条顺序：`srpHandshake` 用 `readFrameTimeout` 边读边分派，
     * 公告就在那段时间里被消费掉，而 `attachFileTransfer` 还没跑。
     */
    @Test
    fun announceThatArrivesBeforeTheHandlerIsInstalledIsReplayed() {
        val client = client()
        try {
            assertTrue("公告必须被文件族认领", client.dispatchFileManagerMessage(announce(7813)))

            val seen = AtomicReference<FileChannelMsg.Announce?>(null)
            client.onFileChannel = { seen.set(it) }

            val got = seen.get()
            assertNotNull("公告在回调装上之前到达时必须被回放，否则文件通道永远不拨号", got)
            assertEquals("回放的必须是那条公告的端口", 7813, got!!.port)
            assertEquals("令牌必须原样带过来（拨号要用它）", TOKEN, got.token)
            assertTrue("available 必须为 true", got.available)
        } finally {
            client.close()
        }
    }

    /** 公告后到（回调已装好）—— 立刻回调，且只回调一次。 */
    @Test
    fun announceThatArrivesAfterTheHandlerIsInstalledIsDeliveredOnce() {
        val client = client()
        try {
            var calls = 0
            val seen = AtomicReference<FileChannelMsg.Announce?>(null)
            client.onFileChannel = { calls++; seen.set(it) }

            client.dispatchFileManagerMessage(announce(7813))

            assertEquals("回调已装好时公告必须立刻送达，且只送一次", 1, calls)
            assertEquals(7813, seen.get()?.port)
        } finally {
            client.close()
        }
    }

    /**
     * 两条公告、回调后装 —— 只回放**最后一条**。
     *
     * 公告是幂等的状态而不是事件：回放两条会让上层对同一条会话拨两次号，
     * 而第二次必然撞 `FILE_CHANNEL_BUSY`。
     */
    @Test
    fun onlyTheLastAnnounceIsReplayed() {
        val client = client()
        try {
            client.dispatchFileManagerMessage(announce(7813))
            client.dispatchFileManagerMessage(announce(7814))

            val seen = AtomicReference<FileChannelMsg.Announce?>(null)
            var calls = 0
            client.onFileChannel = { calls++; seen.set(it) }

            assertEquals("只回放最后一条，不许把两条都补上", 1, calls)
            assertEquals("回放的必须是最后那条公告", 7814, seen.get()?.port)
        } finally {
            client.close()
        }
    }

    /** 没有公告时，装回调不该凭空触发一次。 */
    @Test
    fun installingTheHandlerWithoutAnAnnounceDoesNothing() {
        val client = client()
        try {
            val seen = AtomicReference<FileChannelMsg.Announce?>(null)
            client.onFileChannel = { seen.set(it) }
            assertNull("没有公告就不许回调", seen.get())
        } finally {
            client.close()
        }
    }
}
