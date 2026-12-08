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

    private val activitySource: String by lazy { read("src/main/java/com/nycdesk/app/MainActivity.kt") }

    private val widgetsSource: String by lazy { read("src/main/java/com/nycdesk/app/view/UiWidgets.kt") }

    private fun read(relative: String): String {
        val file = File(relative)
        assertTrue("找不到源文件：${file.absolutePath}", file.isFile)
        return file.readText()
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
    fun theToggleIsAWordSoItCanSayCollapse() {
        // 用户报的：「打开后无法关闭」。按钮上写的必须是**下一步能做的事**。
        assertEquals("展开", LogBoxActions.EXPAND_TEXT)
        assertEquals("收起", LogBoxActions.COLLAPSE_TEXT)
        assertEquals("收起着就写「展开」", "展开", LogBoxActions.toggleLabel(false))
        assertEquals("展开了就写「收起」", "收起", LogBoxActions.toggleLabel(true))
    }

    @Test
    fun theHeaderHasAWordToggleAndNoChevronGlyph() {
        // ③ 标题行里没有三角：▾/▸ 与「查看全部」在用户眼里是同一件事（都像「去别处看」）。
        assertTrue("UiWidgets.kt 不能是空的，否则下面的断言在空文件上也会绿", widgetsSource.isNotEmpty())
        assertFalse("标题行不许再画 ▾", widgetsSource.contains("▾"))
        assertFalse("标题行不许再画 ▸", widgetsSource.contains("▸"))
        assertFalse("那个「三角」字段也不该留着", widgetsSource.contains("chevron"))
        // 好东西在：开关由文字标签给，且标题行里真的挂上去了。
        assertTrue("开关文字要走一份可测的实现", widgetsSource.contains("LogBoxActions.toggleLabel(open)"))
        assertTrue("开关必须能点（就地展开/收起）", widgetsSource.contains("setOnClickListener { setOpen(!isOpen) }"))
    }

    @Test
    fun bothLogBoxesRememberTheirOpenStateWithoutASettingsRow() {
        // ④ 展开态要记住，但**不新增设置项**：存在界面偏好里（SharedPreferences 的界面状态）。
        assertEquals(
            "两页的日志盒都要把展开态记下来",
            2,
            occurrences(activitySource, "logBox.onToggled { open -> saveLogBoxOpen(KEY_LOG_BOX_OPEN_"),
        )
        assertEquals(
            "两页的日志盒都要按记住的状态建出来（否则记了也没用）",
            2,
            occurrences(activitySource, "ui.logBox(\"最近记录\", loadLogBoxOpen(KEY_LOG_BOX_OPEN_"),
        )
        assertTrue("状态落在界面偏好里", activitySource.contains("private fun saveLogBoxOpen(key: String, open: Boolean)"))
        assertTrue(
            "它不是设置项：设置清单里不许出现日志盒的键",
            !activitySource.contains("SettingsCatalog.GENERAL_LOG_BOX"),
        )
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
