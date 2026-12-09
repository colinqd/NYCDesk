package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

/**
 * 日志入口、出口与清除（NYCD-186 / NYCD-196）。
 *
 * 用户原话：「清除掉主页面顶部的日志按钮和功能。主控端和被控端底部的日志添加清除按钮…」，
 * 以及 NYCD-196 的「点开日志后无法关闭」「展开和查看全部重复，直接删除」。
 *
 * 三条断言分两层：
 *   - **行为层**（可跑）：清空缓冲之后正文一定是空态那句；整页日志开着时一次返回只关这一层、
 *     关掉之后回到打开它的那一页；日志盒只留最近两行。
 *   - **形状层**（读源码）：顶栏确实没有那枚按钮、两个页面的日志盒确实都挂了两个动作、
 *     日志盒不再有折叠壳、整页日志确实有页内关闭控件。这一层做不到 View 级断言（本模块没有
 *     instrumentation 测试与设备），所以退到源码形状 —— 它照样会因为「谁把展开按钮加回来」而变红。
 */
class LogBoxActionsTest {

    private val activitySource: String by lazy { read("src/main/java/com/nycdesk/app/MainActivity.kt") }

    private val widgetsSource: String by lazy { read("src/main/java/com/nycdesk/app/view/UiWidgets.kt") }

    private val logBoxActionsSource: String by lazy { read("src/main/java/com/nycdesk/app/view/LogBoxActions.kt") }

    private fun read(relative: String): String {
        val file = File(relative)
        assertTrue("找不到源文件：${file.absolutePath}", file.isFile)
        return file.readText()
    }

    private fun occurrences(text: String, needle: String): Int =
        text.split(needle).size - 1

    /** 源码里 [from] 与 [to] 之间的那一段（用来把断言钉在某个函数/类里）。 */
    private fun between(text: String, from: String, to: String): String {
        val start = text.indexOf(from)
        assertTrue("源文件里找不到：$from", start >= 0)
        val end = text.indexOf(to, start)
        assertTrue("源文件里找不到：$to", end > start)
        return text.substring(start, end)
    }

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
    fun theLogBoxHasNoExpandToggleLeft() {
        // 用户 2026-12-08：「「展开」按钮和相应的功能直接删除，跟「查看全部」按钮的功能重复。」
        assertTrue("LogBoxActions 不能是空文件，否则下面的断言在空文件上也会绿", logBoxActionsSource.isNotEmpty())
        assertFalse("展开/收起的两个文案必须删掉", logBoxActionsSource.contains("EXPAND_TEXT"))
        assertFalse("「下一步能做的事」那个函数也必须删掉", logBoxActionsSource.contains("toggleLabel"))
        assertFalse("日志盒的展开态不许再存", activitySource.contains("KEY_LOG_BOX_OPEN"))
        assertFalse("展开态的读写函数必须删掉", activitySource.contains("loadLogBoxOpen"))
        assertFalse("展开回调必须删掉", activitySource.contains("onToggled"))
    }

    @Test
    fun theLogBoxIsNoLongerWrappedInACollapsible() {
        // 「展开」那个按钮是从可折叠壳长出来的：日志盒不再套它，按钮就没有落点。
        assertTrue("UiWidgets.kt 不能是空的，否则下面的断言在空文件上也会绿", widgetsSource.isNotEmpty())
        val start = widgetsSource.indexOf("class LogBox internal constructor")
        assertTrue("UiWidgets.kt 里必须有 LogBox", start >= 0)
        val tail = widgetsSource.substring(start)
        val end = tail.indexOf("class StatusBadge").let { if (it < 0) tail.length else it }
        val logBox = tail.substring(0, end)
        assertFalse("日志盒不许再套可折叠壳（那个「展开」按钮就是它）", logBox.contains("Collapsible"))
        // 好东西在：两个动作还能挂上去，预览行数由一份可测常量给。
        assertTrue("日志盒必须还能挂标题行动作", logBox.contains("fun addHeaderAction("))
        assertTrue("预览行数要走同一份常量", logBox.contains("LogBoxActions.PREVIEW_LINES"))
    }

    @Test
    fun theWholePageLogHasAnInPageCloseControl() {
        // 用户原话：「点击查看全部可以打开日志但是打开后无法关闭。」
        val page = between(activitySource, "private fun buildLogPage", "private fun showLogPage")
        assertTrue("页内必须有一个关闭控件", page.contains("LogBoxActions.CLOSE_TEXT"))
        assertTrue("它点下去要真的走关闭这一条实现", page.contains("closeLogPage()"))
        assertTrue("关闭实现必须存在", activitySource.contains("private fun closeLogPage()"))
        assertTrue("系统返回也必须落在同一个出口上", activitySource.contains("LogBoxActions.backClosesLogPage(isLogPageOpen())"))
        assertEquals("整页日志的正文仍要落字（不许为了加关闭把日志正文弄掉）", 1, occurrences(activitySource, "fullLogText.text = text"))
    }

    @Test
    fun anOpenLogPageSwallowsTheBackPressBeforeTheExitDialog() {
        // 返回这一下必须先问「日志页开着吗」，再问 BackPolicy —— 顺序反了就会在日志页上弹退出框。
        assertTrue("日志页开着时，一次返回必须只关这一层", LogBoxActions.backClosesLogPage(true))
        assertFalse("日志页关着时，返回交回给 BackPolicy", LogBoxActions.backClosesLogPage(false))
        val closes = LogBoxActions.backClosesLogPage(true)
        val action = if (closes) null else BackPolicy.decide(onHome = true, sinceLastBackMs = 1)
        assertNull("日志页开着时，一条返回都不许落到退出确认上", action)
        assertTrue(
            "handleBack 里必须先判日志页、再交给 BackPolicy",
            activitySource.indexOf("LogBoxActions.backClosesLogPage(isLogPageOpen())") <
                activitySource.indexOf("BackPolicy.decide(onHomePage()"),
        )
    }

    @Test
    fun closingReturnsToThePageThatOpenedIt() {
        // 以前硬编码回主页：从主控端点开日志再返回，人被扔到主页 —— 读起来就是「日志没关」。
        assertEquals("从主控端点开就回主控页", AppShell.Page.CONTROLLER, LogBoxActions.returnPageOnClose(AppShell.Page.CONTROLLER))
        assertEquals("从被控端点开就回被控页", AppShell.Page.CONTROLLED, LogBoxActions.returnPageOnClose(AppShell.Page.CONTROLLED))
        assertNotEquals("不许再固定回主页", AppShell.Page.ROLE, LogBoxActions.returnPageOnClose(AppShell.Page.CONTROLLER))
        assertTrue("打开时必须记下来源页", activitySource.contains("logReturnPage = currentPage"))
    }

    @Test
    fun theLogBoxKeepsOnlyTheLatestLinesInView() {
        assertEquals("日志盒固定两行：一行丢原因，三行挤正文", 2, LogBoxActions.PREVIEW_LINES)
        assertTrue(
            "日志盒的正文必须是尾部预览（不是全文，也不是头部）",
            activitySource.contains("for (box in logBoxes) box.setText(connectLog.tailText(LogBoxActions.PREVIEW_LINES))"),
        )
        assertTrue("整页日志仍要拿到全文", activitySource.contains("fullLogText.text = text"))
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
