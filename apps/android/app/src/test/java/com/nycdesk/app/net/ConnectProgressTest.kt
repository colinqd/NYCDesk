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

    /**
     * 打洞没成之后那一句必须换成"正在通过中继连接"（COL-243）。
     *
     * 现场：界面一直停在「正在尝试打洞（同链路最好的一条路）…」，用户没有任何办法知道
     * 已经改走中继了。怎么让它红过：把 directFirst 里的 relayAfterPunch 换回 racing，
     * 这条断言（文案含"通过中继连接"）红。
     */
    @Test
    fun `打洞没成之后要说正在通过中继连接`() {
        val line = ConnectProgress.relayAfterPunch("100.27.204.28:8443")
        assertTrue(line, line.contains("通过中继连接"))
        assertTrue(line, line.contains("100.27.204.28:8443"))
        assertFalse("不许还写着「正在尝试打洞」：$line", line.contains("正在尝试打洞"))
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

    // ------------------------------------------------------------------
    // 会话通道的硬预算到点（COL-259）
    //
    // 现场（2026-12-11，0.5.11，OPPO/Android 16，局域网直连，切到别的 App）：
    //   连接失败：超过 5000ms 没有结果（这次用的是服务器列表里那一条的 pin；在列表里编辑这台就能换掉它）
    // 那句话在两个地方都错了：5000ms 是**本端** `LegDeadline` 的预算，跟 pin 一点关系没有；
    // 而「没等到回应」与「pin 不符」是完全不同的下一步（等在前台重试 vs 换 pin 会把人引错方向）。
    //
    // 怎么让它红过：删掉 [ConnectProgress.channelDeadlineHint]，三条用例编译不过；
    // 把句子里的「保持 App 在前台」换成任何不带处置的写法，第二条断言红。
    // ------------------------------------------------------------------

    @Test
    fun `通道硬预算到点要说建立会话通道超时，并让用户保持前台再试`() {
        val hint = ConnectProgress.channelDeadlineHint(
            LegDeadline.Expired(5_000, LegDeadline.STAGE_PUNCH_HANDOFF),
            target = "192.168.110.228:7812",
            direct = true,
            wasBackgrounded = false,
        )
        assertTrue(hint, hint.contains("建立会话通道超时"))
        assertTrue("要说清多少毫秒内没有回应：$hint", hint.contains("5000ms"))
        assertTrue("要给出可执行的一步：$hint", hint.contains("前台"))
        assertTrue(hint, hint.contains("192.168.110.228:7812"))
        assertTrue("停在打洞交接那一级要写出来：$hint", hint.contains("打洞交接"))
        assertFalse("没有任何 pin 校验参与，句子不许提 pin：$hint", hint.contains("pin"))
    }

    @Test
    fun `握手期间退到过后台要说进程可能被挂起`() {
        val hint = ConnectProgress.channelDeadlineHint(
            LegDeadline.Expired(5_000, LegDeadline.STAGE_PUNCH_HANDOFF),
            target = "192.168.110.228:7812",
            direct = true,
            wasBackgrounded = true,
        )
        assertTrue("要指出这次连的过程里 App 退到过后台：$hint", hint.contains("后台"))
        assertTrue("要点名原因是进程可能被挂起，而不是对端没开：$hint", hint.contains("挂起"))
        assertTrue(hint, hint.contains("前台"))
        assertFalse(hint, hint.contains("pin"))
    }

    @Test
    fun `通道超时的原文交给中央映射也不许落回 pin 那一支`() {
        val detail = LegDeadline.Expired(5_000, LegDeadline.STAGE_PUNCH_HANDOFF).message!!
        val hint = ConnectProgress.failureHint(
            ConnectStage.CHANNEL,
            detail,
            "192.168.110.228:7812",
            direct = true,
        )
        assertNotNull("这条不是「认不出来的失败」：拿到 null 会退到带 pin 的兜底句", hint)
        assertTrue(hint!!, hint.contains("建立会话通道超时"))
        assertFalse(hint, hint.contains("pin"))
    }

    // ------------------------------------------------------------------
    // 连接中的每个字都要对应一个事实（NYCD-167）
    // ------------------------------------------------------------------

    private fun candidate(addr: String) =
        com.nycdesk.app.protocol.Candidate(addr = addr, port = 7812, proto = "tcp", kind = "host", priority = 100)

    private fun grant() = RelayEndpoint(
        addr = "100.27.204.28",
        port = 8443,
        token = "nrt1.payload.sig",
        sessionId = "android-1764925632000",
        expiresAtMs = 60_000,
    )

    private fun planFor(addr: String, local: List<CandidateRouting.Local>) =
        SessionPath.plan(CandidateRouting.plan(listOf(candidate(addr)), local), grant(), 1_000L)

    @Test
    fun `跨链路候选的计划文案不许写「（直连）」`() {
        val plan = planFor("192.168.110.228", listOf(CandidateRouting.Local("10.69.150.157", 30)))
        val text = ConnectProgress.plannedTarget(plan)
        assertFalse("已知不可能通时不许再写「（直连）」：$text", text.contains("（直连）"))
        assertTrue("要说清走的是中继：$text", text.contains("中继"))
        assertTrue("要说清为什么不能直连：$text", text.contains("不在本机网段"))
        assertTrue("中继入口要念出来：$text", text.contains("100.27.204.28:8443"))
    }

    @Test
    fun `同链路候选照旧写直连`() {
        val plan = planFor("192.168.110.228", listOf(CandidateRouting.Local("192.168.110.217", 24)))
        val text = ConnectProgress.plannedTarget(plan)
        assertTrue("同网段是事实，可以写直连：$text", text.startsWith("192.168.110.228:7812（直连"))
        assertTrue("有中继后备时要说明同时准备着：$text", text.contains("同时准备中继"))
    }

    @Test
    fun `同链路且没有中继后备时只写直连`() {
        val plan = SessionPath.plan(
            CandidateRouting.plan(listOf(candidate("192.168.110.228")), listOf(CandidateRouting.Local("192.168.110.217", 24))),
            null,
            1_000L,
        )
        assertEquals("192.168.110.228:7812（直连）", ConnectProgress.plannedTarget(plan))
    }

    @Test
    fun `判不出来的候选要写未确认`() {
        val plan = planFor("desk-pc.local", listOf(CandidateRouting.Local("10.69.150.157", 30)))
        val text = ConnectProgress.plannedTarget(plan)
        assertTrue("判不出来不许冒充确认：$text", text.contains("未确认"))
        assertTrue("中继必须同时准备：$text", text.contains("同时准备中继"))
    }

    @Test
    fun `连接中同时说出两条腿`() {
        val line = ConnectProgress.racing("192.168.110.228:7812", "100.27.204.28:8443")
        assertTrue(line, line.contains("直连 192.168.110.228:7812"))
        assertTrue("用户要知道中继也在准备，不是白等直连：$line", line.contains("同时准备中继 100.27.204.28:8443"))
    }

    @Test
    fun `回落文案必须带原因`() {
        val line = ConnectProgress.directFailed(
            "192.168.110.228:7812",
            "100.27.204.28:8443",
            "java.net.SocketTimeoutException: connect timed out",
        )
        assertTrue("要写清哪个地址不通：$line", line.contains("直连 192.168.110.228:7812 不通"))
        assertTrue("原因不许被吞掉：$line", line.contains("SocketTimeoutException"))
        assertTrue("要写清切到了哪条路：$line", line.contains("已切中继 100.27.204.28:8443"))
    }

    @Test
    fun `连上之后写实际路径与真的量到的 rtt`() {
        assertEquals(
            "中继那条腿的 rtt 就是信令往返（同一个入口）",
            "已连上：中继 100.27.204.28:8443（rtt 869 ms）",
            ConnectProgress.connectedLine(viaPunch = false, viaRelay = true, target = "100.27.204.28:8443", rttMs = 869),
        )
        assertEquals(
            "打洞有自己的 RTT",
            "已连上：打洞 192.168.110.228:56294（rtt 30 ms）",
            ConnectProgress.connectedLine(viaPunch = true, viaRelay = false, target = "192.168.110.228:56294", rttMs = 30),
        )
        val direct = ConnectProgress.connectedLine(viaPunch = false, viaRelay = false, target = "192.168.110.228:7812", rttMs = null)
        assertTrue("没有测量点就明写未测量，不许拿别的数字冒充：$direct", direct.contains("rtt 未测量"))
    }

    @Test
    fun `失败行把路径写进句子里——直连失败不许报信令`() {
        // 2026-12-09 实测：直连失败时状态行写「失败于：连接信令服务器」，
        // 因为 connectStage 是整页共用的字段，上一次服务器模式的值留在了那儿。
        assertEquals(
            "失败于：核实被控端身份（直连）",
            ConnectProgress.failureStatus(ConnectStage.IDENTITY, direct = true),
        )
        assertEquals(
            "失败于：建立会话通道（直连）",
            ConnectProgress.failureStatus(ConnectStage.CHANNEL, direct = true),
        )
        // 服务器模式下停在信令那一级才允许出现「信令」字样，而且要标明模式。
        assertEquals(
            "失败于：连接信令服务器（服务器模式）",
            ConnectProgress.failureStatus(ConnectStage.SIGNALING, direct = null),
        )
        assertEquals(
            "失败于：建立会话通道（中继）",
            ConnectProgress.failureStatus(ConnectStage.CHANNEL, direct = false),
        )
        assertEquals(
            "失败于：等待首帧",
            ConnectProgress.failureStatus(ConnectStage.FIRST_FRAME, direct = null),
        )
    }

    @Test
    fun `握手期被对端关链说关链，不把人引去改端口`() {
        val hint = ConnectProgress.failureHint(
            ConnectStage.CHANNEL,
            "SSLHandshakeException: connection closed ← EOFException: connection closed",
            "192.168.1.10:7812",
            true,
        )
        assertNotNull(hint)
        assertTrue(hint!!, hint.contains("关闭了连接"))
        assertTrue(hint, hint.contains("192.168.1.10:7812"))
        assertFalse("关链不是「对端不是被控端」：$hint", hint.contains("不是被控端"))
        assertFalse("关链不是超时：$hint", hint.contains("没有应答"))
    }
}
