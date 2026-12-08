package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

/**
 * 日志入口与清除（NYCD-186）。
 *
 * 用户原话：「清除掉主页面顶部的日志按钮和功能。主控端和被控端底部的日志添加清除按钮…」。
 *
 * 两条断言分两层：
 *   - **行为层**（可跑）：清空缓冲之后正文一定是空态那句；
 *   - **形状层**（读源码）：顶栏确实没有那枚按钮、两个页面的日志盒确实都挂了两个动作。
 *     这一层做不到 View 级断言（本模块没有 instrumentation 测试与设备），所以退到源码形状 ——
 *     它照样会因为「谁把顶栏按钮加回来」而变红，红线在代码里而不是在报告里。
 */
class LogBoxActionsTest {

    private val activitySource: String by lazy {
        val file = File("src/main/java/com/nycdesk/app/MainActivity.kt")
        assertTrue("找不到源文件：${file.absolutePath}", file.isFile)
        file.readText()
    }

    private fun occurrences(text: String, needle: String): Int =
        text.split(needle).size - 1

    @Test
    fun topBarNoLongerHasALogButton() {
        assertTrue("buildTopBar 必须在，否则下面的断言在空文件上也会绿", activitySource.contains("private fun buildTopBar"))
        assertEquals("顶栏不许再有日志按钮", 0, occurrences(activitySource, "ui.action(AppShell.LOG_TITLE)"))
        assertTrue("整页日志本身要还在（只是入口换了地方）", activitySource.contains("private fun showLogPage"))
    }

    @Test
    fun bothPagesLogBoxesCarryClearAndViewAll() {
        assertEquals(
            "主控页与被控页的日志盒都要有「清除」",
            2,
            occurrences(activitySource, "logBox.addHeaderAction(LogBoxActions.CLEAR_TEXT)"),
        )
        assertEquals(
            "两页的日志盒都要有「查看全部」（整页日志的新入口）",
            2,
            occurrences(activitySource, "logBox.addHeaderAction(LogBoxActions.VIEW_ALL_TEXT)"),
        )
        assertTrue("清除按钮与整页清空必须走同一份实现", activitySource.contains("private fun clearConnectLog()"))
    }

    @Test
    fun clearLeavesTheEmptyState() {
        val log = ConnectLog()
        log.add("连接中：正在准备 192.168.1.10:7812", atMs = 1_700_000_000_000L)
        assertTrue("前提：清之前有内容", log.text().contains("连接中"))
        assertEquals("清完之后正文就是空态那句", LogBoxActions.EMPTY_TEXT, LogBoxActions.clear(log))
        assertTrue(log.isEmpty())
        assertEquals(ConnectLog.EMPTY, LogBoxActions.EMPTY_TEXT)
    }

    @Test
    fun theNoteSaysWhatClearDoesNotDo() {
        assertTrue(
            "按钮旁必须写清只清界面缓冲：${LogBoxActions.CLEAR_NOTE}",
            LogBoxActions.CLEAR_NOTE.contains("界面缓冲"),
        )
        assertEquals("入口只有一处，报里说得出来", "页面底部日志盒的标题行", LogBoxActions.PAGE_ENTRY)
    }
}
