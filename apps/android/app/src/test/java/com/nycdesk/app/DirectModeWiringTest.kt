package com.nycdesk.app

import com.nycdesk.app.input.TouchGestureTracker
import com.nycdesk.app.support.MainActivitySource
import org.junit.Assert.assertEquals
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
    fun `点画面只记焦点不弹键盘且弹键盘入口仍在底栏键盘槽`() {
        val main = MainActivitySource.textOf("MainActivity.kt")
        val tap = MainActivitySource.sectionIn(main, "pad.onTap = {", "pad.onRelease = {")
        assertTrue("点画面仍要记下「远端焦点已知」", tap.contains("directFocusKnown = true"))
        assertTrue("点画面不许再弹 IME（NYCD-488：默认直连后每点一下都弹键盘）", !tap.contains("showDirectIme"))
        val dock = MainActivitySource.textOf("MainActivityDock.kt")
        assertTrue("直连模式弹键盘的明确入口是底栏键盘槽", dock.contains("showDirectIme(\"dock_keyboard\")"))
        assertTrue("进直连模式仍要弹一次键盘", direct.contains("directImeField?.post { showDirectIme(reason, retry = true) }"))
    }

    @Test
    fun `切到触摸板模式必须给出可见提示`() {
        val input = MainActivitySource.textOf("MainActivityInput.kt")
        val mode = MainActivitySource.sectionIn(
            input,
            "internal fun MainActivity.applyInputMode(",
            "internal fun MainActivity.refreshModeLabel(",
        )
        assertTrue("切模式要写读数行", mode.contains("coordReadout.text = notice"))
        assertTrue("切模式要弹提示（误触第二行「指针模式」后不再静默）", mode.contains("Toast.makeText(this, notice"))
        assertTrue("提示必须说清触摸板的语义与怎么切回", mode.contains("滑动移光标，轻点=左键"))
    }

    @Test
    fun `触摸板增益按桌面物理宽换算且光标位图缩放同源`() {
        val input = MainActivitySource.textOf("MainActivityInput.kt")
        val gain = MainActivitySource.sectionIn(
            input,
            "internal fun MainActivity.updatePointerGain(",
            "internal fun MainActivity.sendAbsolute(",
        )
        assertTrue(
            "桌面物理宽必须取 viewport.remoteWidth（不能拿编码帧宽顶替：宿主降档会让灵敏度漂移）",
            gain.contains("viewport.remoteWidth"),
        )
        assertTrue(
            "裁剪帧按整块桌面在输入面里的宽换算（内容宽 ÷ source.width）",
            gain.contains("fit.contentWidth / fit.source.width"),
        )
        assertTrue("换算统一走 PointerMotionPlanner.gainFor", gain.contains("PointerMotionPlanner.gainFor("))
        val video = MainActivitySource.textOf("MainActivityVideo.kt")
        val geom = MainActivitySource.sectionIn(
            video,
            "internal fun MainActivity.applyVideoGeometry()",
            "val current = videoSurface.layoutParams",
        )
        assertTrue(
            "光标位图缩放（desktopPx）必须与增益同源取 remoteWidth，降档时指针大小不跟着变",
            geom.contains("viewport.remoteWidth"),
        )
    }

    @Test
    fun `键盘动画期间布局回调不再重复刷新几何`() {
        val ime = MainActivitySource.textOf("MainActivityIme.kt")
        val section = MainActivitySource.sectionIn(
            ime,
            "private fun MainActivity.onStageLayoutForIme()",
            "internal fun MainActivity.logImeLift(",
        )
        val guard = section.indexOf("if (imeAnimating) return")
        val sync = section.indexOf("syncImeLift(animated = false)")
        assertTrue("动画期间的布局回调必须在 syncImeLift 之前早退", guard >= 0 && sync > guard)
    }

    @Test
    fun `直连键条把修饰键与特殊键接到各自入口`() {
        assertTrue(
            "键条点击：锁存键走 toggleModifierKey，特殊键走 sendSpecialKey（与缓冲面板一致）",
            direct.contains("onKey = { key -> if (key.toggle) toggleModifierKey(key) else sendSpecialKey(key) }"),
        )
        assertTrue("切回缓冲的入口必须保留", direct.contains("onSwitchBack = {"))
    }

    @Test
    fun `触摸板起手阈值按8dp传入且光标50ms兜底已接线`() {
        val pad = MainActivitySource.textOf("view/InputPadView.kt")
        assertTrue(
            "InputPadView 必须按 density 传入 8dp 起手阈值（42px→28px @560dpi）",
            pad.contains("moveStartSlopPx = TouchGestureTracker.DEFAULT_MOVE_START_SLOP_DP * density"),
        )
        assertEquals("起手阈值常量固定 8dp", 8f, TouchGestureTracker.DEFAULT_MOVE_START_SLOP_DP, 0f)

        val video = MainActivitySource.textOf("MainActivityVideo.kt")
        val onCursor = MainActivitySource.sectionIn(video, "sess.onCursor = {", "sess.onCursorShape = {")
        assertTrue("每条 cursor 之后都要排 50ms 兜底", onCursor.contains("scheduleCursorWaitTimeout()"))
        assertTrue(
            "兜底必须按剩余等待时间 postDelayed 同一个 runnable（不重置 50ms 起点）",
            video.contains("cursorChannel.ptsWaitRemainingMs") &&
                video.contains("viewportHandler.postDelayed(cursorTimeoutRunnable, remaining + 1L)"),
        )
        val onPresented = MainActivitySource.sectionIn(video, "onPresented = {", "withParameterSets(sets)")
        assertTrue(
            "首帧上屏起算等待后必须补排 50ms 兜底（NYCD-510 M3）",
            onPresented.contains("scheduleCursorWaitTimeout()"),
        )
        val main = MainActivitySource.textOf("MainActivity.kt")
        assertTrue(
            "兜底 runnable 必须用同一 presented 水位复查（onFramePresented 无参）并重绘光标层",
            main.contains("cursorChannel.ptsWaitRemainingMs") &&
                main.contains("cursorChannel.onFramePresented()") &&
                main.contains("cursorOverlay.show(cursorChannel.placement())"),
        )
        val channel = MainActivitySource.textOf("net/CursorChannel.kt")
        assertTrue(
            "onFramePresented 必须用可空参数并在锁内赋值（默认实参在锁外读 presented 会被并发写回旧水位，NYCD-510 M2）",
            channel.contains("fun onFramePresented(ptsUs: Long? = null)") &&
                channel.contains("if (ptsUs != null) presented = ptsUs"),
        )
    }
}
