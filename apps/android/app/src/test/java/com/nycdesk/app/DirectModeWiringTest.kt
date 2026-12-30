package com.nycdesk.app

import com.nycdesk.app.support.MainActivitySource
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 直连输入（默认输入方式）的接线守卫：JVM 单测建不出真 MainActivity，行为判据由
 * [com.nycdesk.app.input.DirectImeBridgeTest] 与 `view` 包里的键条用例钉住，这里守接线本身。
 */
class DirectModeWiringTest {

    private val direct = MainActivitySource.textOf("MainActivityDirect.kt")

    @Test
    fun `缺省输入方式是直连且用户切回缓冲的选择被尊重`() {
        assertTrue(
            "KEY_KEYBOARD_DIRECT 缺省必须是 true（用户 2026-12-30 批准默认直连）",
            direct.contains("prefs().getBoolean(KEY_KEYBOARD_DIRECT, true)"),
        )
        assertTrue("切回缓冲必须写回 false（显式选择被记住）", direct.contains("putBoolean(KEY_KEYBOARD_DIRECT, false)"))
    }

    @Test
    fun `直连输入在 UI 线程取锁存修饰键快照并投递成功后释放`() {
        val changed = MainActivitySource.sectionIn(
            direct,
            "internal fun MainActivity.onDirectInputChanged()",
            "internal fun MainActivity.enterDirectMode(",
        )
        val snapshot = changed.indexOf("val locked = modifierState.lockedScanCodes")
        val execute = changed.indexOf("inputExecutor.execute")
        assertTrue("必须在 UI 线程取锁存快照，再交给输入线程", snapshot >= 0 && execute > snapshot)
        assertTrue(
            "快照必须作为 lockedModifiers 传进 directIme.plan",
            changed.contains("directIme.plan(text, composingStart, composingEnd, locked)"),
        )
        val ack = changed.indexOf("directIme.ack(plan.committed)")
        val release = changed.indexOf("modifierState.releaseAfterStroke()")
        val failure = changed.indexOf("return@execute", changed.indexOf("catch"))
        assertTrue("投递成功后必须释放锁存（Ctrl+C 之后不能每个字都带 Ctrl）", release > ack)
        assertTrue("失败分支不许释放锁存（沿用失败不 ack 口径）", failure < 0 || release > failure)
    }

    @Test
    fun `直连键条把修饰键与特殊键接到各自入口`() {
        assertTrue(
            "键条点击：锁存键走 toggleModifierKey，特殊键走 sendSpecialKey（与缓冲面板一致）",
            direct.contains("onKey = { key -> if (key.toggle) toggleModifierKey(key) else sendSpecialKey(key) }"),
        )
        assertTrue("切回缓冲的入口必须保留", direct.contains("onSwitchBack = {"))
    }
}
