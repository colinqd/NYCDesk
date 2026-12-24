package com.nycdesk.app.view

import com.nycdesk.app.net.SessionRouteKind
import org.junit.Assert.*
import org.junit.Test

/**
 * 信息面板文案的单测：五个现场各钉一条 —— 未连接 / 连了没分流 / 连了已分流 / 有丢弃 / 全 0。
 *
 * 为什么要按「现场」测而不是按字段测：这段代码的价值全在**同一堆数字说成什么话**，
 * 字段级断言过得了、合起来的句子仍然可能让用户读成另一种意思（「0」到底是没丢还是没通）。
 */
class SessionInfoTextTest {

    @Test
    fun notConnectedSaysSoInsteadOfZeroes() {
        val text = SessionInfoText.compose(SessionInfoState(connected = false))
        assertTrue(text.startsWith("未连接"))
        // 未连接时绝不能出现「0 fps」这种读数：那是「连上了但没画面」的说法。
        assertEquals(false, text.contains("fps"))
    }

    @Test
    fun connectedWithoutRouteSplit() {
        val text = SessionInfoText.compose(
            SessionInfoState(
                connected = true,
                width = 1920,
                height = 1080,
                fpsTenths = 300,
                kbps = 1200,
                frames = 42,
                tls = "TLSv1.3",
                route = SessionRouteKind.NO_META,
                pinVerified = true,
                displayLabel = "主屏",
                deviceId = "nycdesk-host-64d9bfcfcb50a269",
            ),
        )
        assertTrue(text.contains("1920×1080"))
        assertTrue(text.contains("30.0 fps"))
        assertTrue(text.contains("1200 kbps"))
        assertTrue(text.contains("已收完整帧：42"))
        assertTrue(text.contains("TLSv1.3"))
        assertTrue(text.contains("未分流（本端未设 ALPN/SNI）"))
        assertTrue(text.contains("pin 已校验"))
        // 丢弃四项全 0 也必须印出来，用户才知道「没丢」。
        assertTrue(text.contains("超时 0"))
        assertTrue(text.contains("错片 0"))
        assertTrue(text.contains("流 0"))
        assertTrue(text.contains("溢出 0"))
        assertTrue(text.contains("目标屏：主屏"))
        // 设备 id 只显示短指纹，不铺一整行。
        assertTrue(text.contains("nycdes…a269"))
    }

    @Test
    fun connectedWithRouteSplit() {
        val text = SessionInfoText.compose(
            SessionInfoState(connected = true, tls = "TLSv1.3", route = SessionRouteKind.TUNNEL, pinVerified = true),
        )
        assertTrue(text.contains("已分流（本端已发 ALPN/SNI；对端未回选，属设计如此）"))
        assertEquals(false, text.contains("未分流"))
    }

    /**
     * 回落要能读出来（NYCD-157）：面板只写「中继」时，用户分不清是自己选错了还是探测判错了。
     */
    @Test
    fun relayFallbackIsSpelledOutNextToTheRoute() {
        val text = SessionInfoText.compose(
            SessionInfoState(
                connected = true,
                tls = "TLSv1.3",
                route = SessionRouteKind.RELAY,
                pathNote = "直连 192.168.110.228:7812 不通（SocketTimeoutException）→ 中继",
                pinVerified = true,
            ),
        )
        val link = text.lines().first { it.startsWith("链路：") }
        assertTrue("链路那行必须同时有路由与回落事实：$link", link.contains("中继"))
        assertTrue(link.contains("直连 192.168.110.228:7812 不通"))
        assertTrue("加密与身份那两段不许被挤掉：$link", link.contains("TLSv1.3") && link.contains("pin 已校验"))
    }

    @Test
    fun noFallbackMeansNoExtraPhrase() {
        val text = SessionInfoText.compose(
            SessionInfoState(connected = true, tls = "TLSv1.3", route = SessionRouteKind.DIRECT, pinVerified = true),
        )
        assertEquals(false, text.contains("不通"))
    }

    @Test
    fun dropsAreShown() {
        val text = SessionInfoText.compose(
            SessionInfoState(
                connected = true,
                dropTimeout = 3,
                dropMismatch = 1,
                dropStream = 2,
                dropOverflow = 0,
            ),
        )
        assertTrue(text.contains("超时 3"))
        assertTrue(text.contains("错片 1"))
        assertTrue(text.contains("流 2"))
        assertTrue(text.contains("溢出 0"))
    }

    @Test
    fun pendingQueueDropsAreShown() {
        val text = SessionInfoText.compose(
            SessionInfoState(connected = true, dropPending = 4),
        )
        assertTrue("回显队列丢弃数必须进诊断行：$text", text.contains("回显队列 4"))
    }

    @Test
    fun allZeroStillRendersReadableLines() {
        val text = SessionInfoText.compose(SessionInfoState(connected = true))
        assertTrue(text.contains("画面：未知"))
        assertTrue(text.contains("0.0 fps"))
        assertTrue(text.contains("明文/未知"))
        assertTrue(text.contains("目标屏：未知 · 被控端：未知"))
        // 9 行 = 画面 / 已收完整帧 / 目标码率 / 实测接收 / 目标分辨率 / 链路 / 丢弃 /
        // QoS（第 8 行：未上报时一行说明）/ 目标屏。数量本身是断言的一部分：少了说明有人
        // 把 QoS 那行删了或拼进了别的行（用户评审第 2 条要的就是它单独成行）。
        assertEquals(9, text.split("\n").size)
    }

    @Test
    fun adaptiveOnShowsTargetsAlongsideMeasuredBitrate() {
        val text = SessionInfoText.compose(
            SessionInfoState(
                connected = true,
                width = 1920,
                height = 1080,
                kbps = 470,
                target = com.nycdesk.app.net.SessionTargets(
                    kbps = 512, fps = 15, width = 1280, height = 720,
                ),
            ),
        )
        // 「目标」与「实测」必须并排出现：只有把 512 与 470 放在一起，用户才能判断
        // 「系统降档了且真的按新码率发」——单看任何一个都分不清"降了"和"降了但没生效"。
        assertTrue(text.contains("目标码率：512 kbps · 目标 15 fps"))
        assertTrue(text.contains("实测接收：470 kbps"))
        assertTrue(text.contains("目标分辨率：1280×720"))
    }

    @Test
    fun adaptiveOffSaysNotEnabledInsteadOfZero() {
        val text = SessionInfoText.compose(
            SessionInfoState(connected = true, width = 1920, height = 1080, kbps = 0),
        )
        // 0 不许印成「目标码率：0 kbps」——那是"对方打算发零字节"，与"没有自适应"是两件事。
        assertTrue(text.contains("目标码率：未启用"))
        assertEquals(false, text.contains("目标码率：0 kbps"))
        assertTrue(text.contains("目标分辨率：未缩放（按源分辨率 1920×1080 发）"))
    }

    @Test
    fun targetWidthOnlyStillRendersScaledLine() {
        // 高度为 0（被控端不知道源宽高比）时不能拼出「1280×0」这种读数。
        val text = SessionInfoText.compose(
            SessionInfoState(
                connected = true,
                width = 1920,
                height = 1080,
                target = com.nycdesk.app.net.SessionTargets(kbps = 900, fps = 10, width = 1280),
            ),
        )
        assertTrue(text.contains("目标码率：900 kbps · 目标 10 fps"))
        assertTrue(text.contains("目标分辨率：未缩放（按源分辨率 1920×1080 发）"))
    }

    @Test
    fun shortDeviceIdEdges() {
        assertNull(SessionInfoText.shortDeviceId(null))
        assertNull(SessionInfoText.shortDeviceId("   "))
        assertEquals("nycdesk-abc", SessionInfoText.shortDeviceId("nycdesk-abc"))
        assertEquals("abcdef…wxyz", SessionInfoText.shortDeviceId("abcdef-0123456789-wxyz"))
    }

    @Test
    fun floorIsSpelledOutSoUsersKnowWhyBitrateStops() {
        val text = SessionInfoText.compose(
            SessionInfoState(
                connected = true,
                width = 1920,
                height = 1080,
                kbps = 1180,
                target = com.nycdesk.app.net.SessionTargets(
                    kbps = 1200, fps = 30, width = 1920, height = 1080, floorKbps = 1200,
                ),
            ),
        )
        // 现场（2026-11-30）：目标码率 200 kbps 的 1080p。现在停在地板上，面板必须说清
        // 「不再降码率」是设计，而不是链路好了 —— 否则用户只会看到"还是糊"。
        assertTrue(text.contains("已到 1200 kbps 地板"))
    }

    @Test
    fun qosCountersAreShownWhenReported() {
        val text = SessionInfoText.compose(
            SessionInfoState(
                connected = true,
                width = 1920,
                height = 1080,
                qos = com.nycdesk.app.net.SessionQos(
                    reported = true,
                    captureFps = 30,
                    encoderSubmitFps = 30,
                    encodeLatencyP95Ms = 4,
                    encoderQueueDepth = 1,
                    encodedKbps = 1400,
                    contentSkip = 900,
                    txFrames = 12000,
                    rxFrames = 30,
                    partialFrameDrops = 2,
                    idleMs = 0,
                ),
            ),
        )
        assertTrue(text.contains("采集 30 fps"))
        assertTrue(text.contains("编码耗时 p95 4 ms"))
        assertTrue(text.contains("静止跳过 900 帧"))
        // 「本端残帧」与「链路丢帧」必须分开：用户评审第 2 条原文是「禁止再合并成一个 dropped」。
        assertTrue(text.contains("本端残帧 2"))
    }

    @Test
    fun qosNotReportedSaysSoInsteadOfZeroes() {
        val text = SessionInfoText.compose(SessionInfoState(connected = true))
        assertTrue(text.contains("被控端 QoS：未上报"))
        assertEquals(false, text.contains("采集 0 fps"))
    }
}
