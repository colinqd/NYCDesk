package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.util.TimeZone

/**
 * 连接日志盒子（规格 §3 `log-box`）：上限、顺序、时间戳、空态。
 *
 * 为什么要测上限：这是唯一一份留在内存里的日志，会话可以挂几小时；没有上限就是
 * 一条慢慢涨的内存泄漏，而它在界面上只表现为「越用越卡」。
 */
class ConnectLogTest {

    @Test
    fun keepsInsertionOrderAndTimestamps() {
        val log = ConnectLog(limit = 5)
        log.add("开始连接", atMs = 1_700_000_000_000)
        log.add("会话已建立", atMs = 1_700_000_003_000)
        assertEquals(listOf("开始连接", "会话已建立"), log.lines().map { it.text })
        assertEquals(
            "22:13:20  开始连接\n22:13:23  会话已建立",
            log.text(TimeZone.getTimeZone("UTC")),
        )
    }

    @Test
    fun dropsTheOldestLineBeyondTheLimit() {
        val log = ConnectLog(limit = 2)
        log.add("一", atMs = 1)
        log.add("二", atMs = 2)
        log.add("三", atMs = 3)
        assertEquals(listOf("二", "三"), log.lines().map { it.text })
    }

    @Test
    fun trimsAndIgnoresAnEmptyBufferInTheText() {
        val log = ConnectLog(limit = 3)
        assertTrue(log.isEmpty())
        assertEquals(ConnectLog.EMPTY, log.text(TimeZone.getTimeZone("UTC")))
        log.add("  换行结尾  \n", atMs = 0)
        assertEquals("00:00:00  换行结尾", log.text(TimeZone.getTimeZone("UTC")))
        assertFalse(log.isEmpty())
    }

    @Test
    fun clearEmptiesEveryLine() {
        val log = ConnectLog()
        log.add("x")
        log.clear()
        assertTrue(log.isEmpty())
        assertEquals(ConnectLog.EMPTY, log.text(TimeZone.getTimeZone("UTC")))
    }

    @Test
    fun clockIsTwoDigitHoursMinutesSeconds() {
        assertEquals("00:00:05", ConnectLog.clock(5_000, TimeZone.getTimeZone("UTC")))
        assertEquals("09:07:03", ConnectLog.clock(32_823_000, TimeZone.getTimeZone("UTC")))
    }

    @Test(expected = IllegalArgumentException::class)
    fun rejectsANonPositiveLimit() {
        ConnectLog(limit = 0)
    }
}
