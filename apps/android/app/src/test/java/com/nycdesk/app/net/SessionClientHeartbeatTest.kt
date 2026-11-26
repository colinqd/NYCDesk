package com.nycdesk.app.net

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import java.security.cert.CertificateException
import javax.net.ssl.X509TrustManager
import org.junit.Test

/**
 * P2P 心跳保活单测：空帧格式 + 心跳线程生命周期。
 * 帧写字节的正确性由真机长空闲验收覆盖（9s 阈值内不断链）。
 */
class SessionClientHeartbeatTest {

    @Test
    fun heartbeatFrame_isExactlyFourZeroBytes() {
        // host 把 0 长度帧当心跳（不下交、只刷新链路存活），必须是恰好 4 字节 [0,0,0,0]
        val frame = Framing.appendFrame(ByteArray(0))
        assertEquals(4, frame.size)
        assertArrayEquals(byteArrayOf(0, 0, 0, 0), frame)
        assertEquals(0L, Framing.readLength(frame))
    }

    @Test
    fun heartbeatFrame_parsesAsEmptyFrameNotConfusedWithJson() {
        val reader = FrameReader()
        val frames = reader.feed(Framing.appendFrame(ByteArray(0)))
        assertEquals(1, frames.size)
        assertEquals(0, frames[0].size)
        // 真实 JSON 至少 "{}" 两字节，0 长度不会与任何控制消息混淆
        assertTrue(frames[0].isEmpty())
    }

    @Test
    fun p2pTrustManager_rejectsMissingChain() {
        // 会话通道的信任模型是"仅 pin"：宁可拒绝，也不能在没有证书时静默放行。
        val tm = TlsPin.pinOnlyTrustManagers(TlsPin.DEFAULT_PIN_HEX).first() as X509TrustManager
        try {
            tm.checkServerTrusted(null, "ECDHE_ECDSA")
            throw AssertionError("缺证书链必须抛 CertificateException")
        } catch (e: CertificateException) {
            assertTrue(e.message!!.contains("未提供证书链"))
        }
    }

    @Test
    fun p2pSessionClient_startsWithoutTlsMetadataBeforeConnect() {
        // 未连接时不能预先谎报"已加密"：界面读的就是这两个字段。
        val client = SessionClient("127.0.0.1", 1, pinHex = TlsPin.DEFAULT_PIN_HEX)
        assertNull(client.negotiatedProtocol)
        assertNull(client.verifiedPin)
        client.close()
    }

    @Test
    fun startHeartbeat_createsNamedDaemonThread() {
        val client = SessionClient("127.0.0.1", 1)
        // 不 connect：output 为 null 时心跳写会抛异常并静默退出，不影响线程创建/命名断言
        client.startHeartbeat(intervalMs = 50)
        val thread = client.heartbeatThreadRef
        assertNotNull(thread)
        assertEquals("nycdesk-p2p-heartbeat", thread!!.name)
        assertTrue(thread.isDaemon)
        client.close()
    }

    @Test
    fun startHeartbeat_isIdempotent() {
        val client = SessionClient("127.0.0.1", 1)
        client.startHeartbeat(intervalMs = 50)
        val first = client.heartbeatThreadRef
        client.startHeartbeat(intervalMs = 50)
        assertEquals(first, client.heartbeatThreadRef)
        client.close()
    }

    @Test
    fun close_stopsAndClearsHeartbeatThread() {
        val client = SessionClient("127.0.0.1", 1)
        client.startHeartbeat(intervalMs = 50)
        assertNotNull(client.heartbeatThreadRef)
        client.close()
        assertNull(client.heartbeatThreadRef)
    }
}
