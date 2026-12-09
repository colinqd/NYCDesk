package com.nycdesk.app.media

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 被控页状态行的「捕获范围」文案（NYCD-197）。
 *
 * 判据是**不许让用户猜**：有会话时写清范围；没会话时不许留一个会过期的范围。
 */
class CaptureScopeTest {

    @Test
    fun statusLineNamesTheScopeWhenKnown() {
        assertEquals(
            "状态：被控中 · 捕获范围：整个屏幕",
            CaptureScope.statusText("状态：被控中", CaptureScope.WholeScreen),
        )
    }

    @Test
    fun systemChoiceLabelsBothPossibilities() {
        // 用户自己选了单应用时，这一行是唯一说真话的地方：两种范围都要点到，不许只说「整个屏幕」。
        val text = CaptureScope.statusText("状态：被控中", CaptureScope.SystemChoice)
        assertTrue(text, text.contains("单个应用"))
        assertTrue(text, text.contains("整个屏幕"))
    }

    @Test
    fun noSessionMeansNoScopeText() {
        assertEquals("状态：未开启被控", CaptureScope.statusText("状态：未开启被控", null))
    }
}
