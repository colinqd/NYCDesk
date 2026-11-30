package com.nycdesk.app.view

import com.nycdesk.app.net.SessionRouteKind
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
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
    fun allZeroStillRendersReadableLines() {
        val text = SessionInfoText.compose(SessionInfoState(connected = true))
        assertTrue(text.contains("画面：未知"))
        assertTrue(text.contains("0.0 fps"))
        assertTrue(text.contains("明文/未知"))
        assertTrue(text.contains("目标屏：未知 · 被控端：未知"))
        assertEquals(5, text.split("\n").size)
    }

    @Test
    fun shortDeviceIdEdges() {
        assertNull(SessionInfoText.shortDeviceId(null))
        assertNull(SessionInfoText.shortDeviceId("   "))
        assertEquals("nycdesk-abc", SessionInfoText.shortDeviceId("nycdesk-abc"))
        assertEquals("abcdef…wxyz", SessionInfoText.shortDeviceId("abcdef-0123456789-wxyz"))
    }
}
