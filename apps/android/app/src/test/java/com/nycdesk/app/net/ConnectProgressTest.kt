package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 连接过程「卡在哪一级」的验收（NYCD-160）。
 *
 * 现场：连接页按下按钮之后到画面出来，界面一个字都不变；失败时抛出来的是
 * `failed to connect to /192.168.110.228 (port 7812) after 2000ms` 或 `Read timed out`。
 * 用户没法回答「卡在探测、拨号、TLS、pin、SRP 还是首帧」，也没法照着这句英文做下一步。
 *
 * 造红的办法：把 [ConnectProgress.failureHint] 退回成恒返回 null（骨架版就是这样），
 * `信令拨号超时` / `直连被控端超时` / `中继超时` / `被拒` 四条立刻变红。
 */
class ConnectProgressTest {

    @Test
    fun `每一级都有用户能读的名字，进度行带上目标地址`() {
        assertEquals("连接信令服务器", ConnectStage.SIGNALING.label)
        assertEquals("核实被控端身份", ConnectStage.IDENTITY.label)
        assertEquals(
            "直连那一级要把目标地址念出来",
            "正在核实被控端身份：192.168.1.10:7812…",
            ConnectProgress.progress(ConnectStage.IDENTITY, "192.168.1.10:7812"),
        )
        assertEquals("核实配对码", ConnectStage.LOOKUP.label)
        assertEquals("判定直连是否可达", ConnectStage.ROUTE.label)
        assertEquals("建立会话通道", ConnectStage.CHANNEL.label)

        val line = ConnectProgress.progress(ConnectStage.CHANNEL, "192.168.110.228:7812")
        assertTrue(line, line.contains("建立会话通道"))
        assertTrue(line, line.contains("192.168.110.228:7812"))
        assertEquals("正在检查地址与配对码…", ConnectProgress.progress(ConnectStage.PREPARE, null))
    }

    @Test
    fun `信令拨号超时要说清这里填的是信令服务器`() {
        val hint = ConnectProgress.failureHint(
            ConnectStage.SIGNALING,
            "failed to connect to /192.168.110.228 (port 9000) after 6000ms",
            "192.168.110.228:9000",
            direct = null,
        )
        assertNotNull("超时必须有可照做的解释", hint)
        assertTrue(hint!!, hint.contains("信令服务器"))
        assertTrue(hint, hint.contains("不是被控端"))
        assertFalse("不许把英文底层原文丢给用户：$hint", hint.contains("failed to connect"))
    }

    @Test
    fun `直连被控端超时要说清同一个 WiFi 与单会话`() {
        val hint = ConnectProgress.failureHint(
            ConnectStage.CHANNEL,
            "failed to connect to /192.168.110.228 (port 7812) after 2000ms",
            "192.168.110.228:7812",
            direct = true,
        )
        assertNotNull(hint)
        assertTrue(hint!!, hint.contains("192.168.110.228:7812"))
        assertTrue("要说清被控端在等他什么：$hint", hint.contains("同一个 WiFi"))
        assertTrue("第二台主控端只能等对方断开：$hint", hint.contains("一条会话"))
    }

    @Test
    fun `中继超时不许说成局域网问题`() {
        val hint = ConnectProgress.failureHint(
            ConnectStage.CHANNEL,
            "Read timed out",
            "100.27.204.28:8443",
            direct = false,
        )
        assertNotNull(hint)
        assertTrue(hint!!, hint.contains("中继"))
        assertFalse("中继超时与同 WiFi 无关：$hint", hint.contains("同一个 WiFi"))
    }

    @Test
    fun `身份类失败原样交给调用方，不许在这里洗成网络问题`() {
        assertNull(
            "pin 不符有更精确的处置文案，不能被翻译成'网络不通'",
            ConnectProgress.failureHint(
                ConnectStage.CHANNEL,
                "TLS_PIN_MISMATCH: 期望 1111…，实际 2222…",
                "192.168.110.228:7812",
                direct = true,
            ),
        )
        assertNull(
            ConnectProgress.failureHint(
                ConnectStage.CHANNEL,
                "SRP 握手失败：AUTH_FAILED：配对码不匹配",
                "192.168.110.228:7812",
                direct = true,
            ),
        )
        assertNull(
            ConnectProgress.failureHint(
                ConnectStage.LOOKUP,
                "PAIR_CODE_INVALID",
                "100.27.204.28:8443",
                direct = null,
            ),
        )
    }

    @Test
    fun `直连失败后中继也超时，不许让用户去查自家 WiFi`() {
        val hint = ConnectProgress.failureHint(
            ConnectStage.CHANNEL,
            "RELAY_UNAVAILABLE: relay 100.27.204.28:8443 timed out",
            "100.27.204.28:8443",
            direct = true,
        )
        assertNotNull(hint)
        assertTrue(hint!!, hint.contains("中继"))
        assertFalse("这一跳已经不在局域网里：$hint", hint.contains("同一个 WiFi"))
    }

    @Test
    fun `连接被拒分成服务器没起来与被控端没监听`() {
        val signaling = ConnectProgress.failureHint(
            ConnectStage.SIGNALING,
            "failed to connect to /100.27.204.28 (port 8443) after 6000ms: isConnected failed: ECONNREFUSED",
            "100.27.204.28:8443",
            direct = null,
        )
        assertNotNull(signaling)
        assertTrue(signaling!!, signaling.contains("信令服务器"))
        assertTrue(signaling, signaling.contains("端口"))

        val channel = ConnectProgress.failureHint(
            ConnectStage.CHANNEL,
            "failed to connect to /192.168.110.228 (port 7812) after 2000ms: isConnected failed: ECONNREFUSED",
            "192.168.110.228:7812",
            direct = true,
        )
        assertNotNull(channel)
        assertTrue(channel!!, channel.contains("被控端"))
        assertTrue(channel, channel.contains("没有在监听"))
    }

    @Test
    fun `TLS 握不上手要说可能不是被控端`() {
        val hint = ConnectProgress.failureHint(
            ConnectStage.CHANNEL,
            "javax.net.ssl.SSLHandshakeException: Remote host terminated the handshake",
            "192.168.110.228:7812",
            direct = true,
        )
        assertNotNull(hint)
        assertTrue(hint!!, hint.contains("TLS"))
        assertTrue(hint, hint.contains("不是被控端"))
    }

    @Test
    fun `认不出来的失败不猜处置`() {
        assertNull(
            ConnectProgress.failureHint(
                ConnectStage.CHANNEL,
                "some unexpected failure",
                "192.168.110.228:7812",
                direct = true,
            ),
        )
    }
}
