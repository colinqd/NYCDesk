package com.nycdesk.app.crypto

import com.nycdesk.app.protocol.FileMsg
import com.nycdesk.app.protocol.Json
import org.junit.Assert.assertTrue
import org.junit.Test
import java.math.BigInteger

/**
 * 会话握手里的能力位（schema_rev 21）：`file_transfer` 必须报出去。
 *
 * 为什么单独一条：能力位漏报不会让任何一条消息解析失败，表现是"什么都没发生" ——
 * 对端不会拒绝，只是不把这次会话当成支持文件传输的。这种缺失只能靠断言钉住。
 *
 * 「别另造一套」的口径：Android 侧唯一带 capabilities 的消息就是 session.hello
 * （[Srp6a.encodeHello]），所以能力位就报在那里，与宿主 register 的裸名写法一致
 * （input / video / camera 同一种风格）。
 */
class HelloCapabilityTest {

    @Test
    fun `HELLO 声明 file_transfer 能力位`() {
        val srp = Srp6a()
        val nonce = byteArrayOf(0, 0, 0, 0, 0, 0, 0, 7)
        val hello = Json.parse(
            srp.encodeHello(BigInteger.valueOf(9), nonce, Srp6a.DEVICE_ID),
        ) as Map<*, *>
        val raw = hello["capabilities"]
        assertTrue("capabilities 必须是字符串数组：$raw", raw is List<*> && (raw as List<*>).all { it is String })
        assertTrue(
            "HELLO 必须声明 file_transfer（裸名，与宿主 input/video/camera 同一写法）：$raw",
            (raw as List<*>).contains(FileMsg.CAP_FILE_TRANSFER),
        )
    }
}
