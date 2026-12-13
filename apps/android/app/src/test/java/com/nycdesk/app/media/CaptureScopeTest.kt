package com.nycdesk.app.media

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 被控页「捕获范围」那一行（NYCD-197）。
 *
 * 判据是**不许让用户猜**：有会话时写清范围；没会话时不许留一个会过期的范围。
 * 这一行只说范围、不带状态词——状态词由底部状态条唯一持有（2026-12-13 去重）。
 */
class CaptureScopeTest {

    @Test
    fun scopeLineNamesTheScopeWhenKnown() {
        assertEquals("捕获范围：整个屏幕", CaptureScope.scopeLine(CaptureScope.WholeScreen))
    }

    @Test
    fun systemChoiceLabelsBothPossibilities() {
        // 用户自己选了单应用时，这一行是唯一说真话的地方：两种范围都要点到，不许只说「整个屏幕」。
        val text = CaptureScope.scopeLine(CaptureScope.SystemChoice)!!
        assertTrue(text, text.contains("单个应用"))
        assertTrue(text, text.contains("整个屏幕"))
    }

    @Test
    fun noSessionMeansNoScopeText() {
        assertNull(CaptureScope.scopeLine(null))
    }
}
