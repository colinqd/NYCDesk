package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

/**
 * 返回手势的两级判定（NYCD-186，用户 2026-12-08）。
 *
 * 用户原话：「程序从边缘往中间滑动一次就直接退出程序回到桌面不方便，改为连续滑动两次弹出
 * 退出确认对话框，确认后退出程序。否则，只滑动一次的话回到上一页面。」
 *
 * 判定在 [BackPolicy]（纯 Kotlin，可跑）；Activity 是不是真的按结论执行，用源码形状断言 ——
 * 本模块没有 instrumentation，但「有人把 finish() 直接写进返回键」这种回退会立刻变红。
 */
class BackPolicyTest {

    private val mainActivity: String by lazy { read("src/main/java/com/nycdesk/app/MainActivity.kt") }

    private val appShell: String by lazy { read("src/main/java/com/nycdesk/app/view/AppShell.kt") }

    private fun read(relative: String): String {
        val file = File(relative)
        assertTrue("找不到源文件：${file.absolutePath}", file.isFile)
        return file.readText()
    }

    private fun occurrences(text: String, needle: String): Int = text.split(needle).size - 1

    @Test
    fun oneBackOutsideHomeGoesBackToHome() {
        for (since in listOf(null, 0L, 100L, 2_000L, 60_000L)) {
            assertEquals(
                "不在主页时，返回就是回主页（since=$since）",
                BackPolicy.Action.NavigateBack,
                BackPolicy.decide(onHome = false, sinceLastBackMs = since),
            )
        }
    }

    @Test
    fun firstBackOnHomeDoesNothingAtAll() {
        assertEquals(BackPolicy.Action.Ignore, BackPolicy.decide(onHome = true, sinceLastBackMs = null))
    }

    @Test
    fun secondBackWithinTheWindowAsksBeforeExiting() {
        assertEquals(BackPolicy.Action.ShowExitConfirm, BackPolicy.decide(onHome = true, sinceLastBackMs = 0L))
        assertEquals(BackPolicy.Action.ShowExitConfirm, BackPolicy.decide(onHome = true, sinceLastBackMs = 1_999L))
        assertEquals(
            "边界：正好 2 秒也算连续两次",
            BackPolicy.Action.ShowExitConfirm,
            BackPolicy.decide(onHome = true, sinceLastBackMs = BackPolicy.DOUBLE_WINDOW_MS),
        )
    }

    @Test
    fun backAfterTheWindowIsANewFirstBackAndNegativeClockIsIgnored() {
        assertEquals(
            "超过窗口就是又一下新的：不弹框",
            BackPolicy.Action.Ignore,
            BackPolicy.decide(onHome = true, sinceLastBackMs = BackPolicy.DOUBLE_WINDOW_MS + 1),
        )
        assertEquals(
            "时钟回拨（负数）宁可不弹框",
            BackPolicy.Action.Ignore,
            BackPolicy.decide(onHome = true, sinceLastBackMs = -5L),
        )
    }

    @Test
    fun theExitDialogSaysTheSessionWillDrop() {
        assertTrue("标题要问清是不是要退出：${BackPolicy.EXIT_TITLE}", BackPolicy.EXIT_TITLE.contains("退出"))
        assertTrue(
            "正文必须写清后果（会话会断）：${BackPolicy.EXIT_MESSAGE}",
            BackPolicy.EXIT_MESSAGE.contains("会话") && BackPolicy.EXIT_MESSAGE.contains("断开"),
        )
        assertEquals("退出", BackPolicy.EXIT_CONFIRM)
        assertEquals("取消", BackPolicy.EXIT_CANCEL)
        assertTrue("窗口就是 2 秒", BackPolicy.DOUBLE_WINDOW_MS == 2_000L)
    }

    @Test
    fun theActivityOnlyExecutesThePolicyAndNeverExitsOnOneSwipe() {
        // 唯一的判定入口：结论只由 BackPolicy 给。
        assertEquals(
            "返回的结论必须来自 BackPolicy.decide（只许一处）",
            1,
            occurrences(mainActivity, "BackPolicy.decide("),
        )
        assertTrue(
            "API 33+ 要走 OnBackInvokedCallback（预测性返回的现代入口）",
            mainActivity.contains("registerOnBackInvokedCallback"),
        )
        assertTrue(
            "24..32 只有 onBackPressed 这一条框架 API（模块里没有 androidx，也不许为它加依赖）",
            mainActivity.contains("override fun onBackPressed()"),
        )
        // 反面对照：「用 moveTaskToBack 假装退出」和「返回键直接 finish()」都不许出现。
        assertFalse("不许 moveTaskToBack 假冒退出", mainActivity.contains("moveTaskToBack"))
        assertEquals(
            "finish() 只许出现在退出确认的「退出」按钮里",
            1,
            occurrences(mainActivity, "-> finish()"),
        )
        assertTrue("退出确认按钮要用危险色", mainActivity.contains("AlertDialog.BUTTON_POSITIVE"))
    }

    @Test
    fun theFirstNavItemIsCalledHomeNotTheOldLabel() {
        assertEquals("主页", AppShell.Page.ROLE.title)
        assertEquals("主页", AppShell.Page.ROLE.navLabel)
        assertTrue("读屏那句也要跟着改", AppShell.navDescription(AppShell.Page.ROLE).startsWith("主页"))
        // 验收要求：界面源码里再也 grep 不到旧标签。
        assertFalse("AppShell 里还有旧标签", appShell.contains("角色选择"))
        assertFalse("MainActivity 里还有旧标签", mainActivity.contains("角色选择"))
    }
}
