package com.nycdesk.app

import com.nycdesk.app.support.MainActivitySource
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 系统输入法浮在 stage 上（沉浸式下 adjustResize 不压矮 stage）时，键盘面板与直连键条
 * 必须让开被 IME 盖住的那段（NYCD-513）。行为判据在 `view` 包的渲染/滚动用例里，这里守
 * Activity 接线本身：让位高度取「底栏与 IME 浮层较大者」、高度上限按键盘上方可见区算、
 * IME 高度变化后重摆、拖动夹取与落位同一份让位。
 */
class ImeKeyboardWiringTest {

    private val dock = MainActivitySource.textOf("MainActivityDock.kt")
    private val ime = MainActivitySource.textOf("MainActivityIme.kt")
    private val direct = MainActivitySource.textOf("MainActivityDirect.kt")
    private val panelView = MainActivitySource.textOf("view/KeyboardPanelView.kt")
    private val placement = MainActivitySource.textOf("view/KeyboardPanelPlacement.kt")

    @Test
    fun `键盘面板与直连键条底部让位同时避开底栏和系统输入法`() {
        val area = MainActivitySource.sectionIn(
            dock,
            "internal fun MainActivity.keyboardArea()",
            "internal fun MainActivity.dockKeyboardInsetPx()",
        )
        assertTrue(
            "keyboardArea 的 bottomInset 必须用 keyboardBottomInsetPx（max 底栏/IME 浮层）",
            area.contains("bottomInsetPx = keyboardBottomInsetPx()"),
        )
        assertTrue(
            "底部让位要按 KeyboardShelf.bottomInsetPx(dockInset, imeOverlap) 取大者",
            dock.contains("KeyboardShelf.bottomInsetPx(dockKeyboardInsetPx(), imeOverlapPx())"),
        )
        val bar = MainActivitySource.sectionIn(
            direct,
            "internal fun MainActivity.placeDirectBar()",
            "/** 清空直连落点",
        )
        assertTrue(
            "直连键条必须贴在 IME 上沿而不是被 IME 盖住：placeDirectBar 用 keyboardBottomInsetPx()",
            bar.contains("val bottom = keyboardBottomInsetPx()"),
        )
        val build = MainActivitySource.sectionIn(
            dock,
            "internal fun MainActivity.buildKeyboardPanel()",
            "internal fun MainActivity.placeKeyboardPanel()",
        )
        assertTrue(
            "拖动夹取必须与落位同一份底部让位（注入 keyboardBottomInsetPx）",
            build.contains("bottomInsetPx = { keyboardBottomInsetPx() }"),
        )
        assertTrue(
            "拖动夹取不再用固定 56dp 的 KeyboardShelf.bottomInsetPx(density)",
            placement.contains("bottomInsetPx: Int") && !placement.contains("KeyboardShelf.bottomInsetPx(density)"),
        )
    }

    @Test
    fun `面板高度上限按键盘上方可见区计算而不是整块 stage`() {
        val place = MainActivitySource.sectionIn(
            dock,
            "internal fun MainActivity.placeKeyboardPanel()",
            "internal fun MainActivity.applyKeyboardPosition(",
        )
        assertTrue(
            "量内容与 55% 上限都必须以 keyboardVisibleHeightPx()（键盘上方可见区）为基准，极矮时用 panelHeightPx 兜底",
            place.contains("val visibleHeight = keyboardVisibleHeightPx()") &&
                place.contains("panel.contentHeightFor(width, visibleHeight)") &&
                place.contains("KeyboardPad.panelHeightPx(contentHeight, visibleHeight, density)"),
        )
        assertTrue(
            "面板高度变化后要把当前展开页重新滚进视口（IME 弹出把展开功能键挤出视口）",
            place.contains("panel.revealVisiblePage()"),
        )
        assertTrue(
            "可见区高度 = stage 高度 − IME 浮层遮住的高度",
            dock.contains("KeyboardShelf.visibleHeightPx(stage.height, imeOverlapPx())"),
        )
    }

    @Test
    fun `输入法高度变化后重摆键盘面板与直连键条`() {
        val apply = MainActivitySource.sectionIn(
            ime,
            "internal fun MainActivity.applyImeHeight(",
            "internal fun MainActivity.syncImeLift(",
        )
        assertTrue(
            "IME 高度落定（非动画帧）后必须重摆键盘面板与直连键条：浮层弹出时 stage 不缩，只能靠这条",
            apply.contains("if (!animated)") &&
                apply.contains("placeDirectBar()") && apply.contains("placeKeyboardPanel()"),
        )
        val residual = MainActivitySource.sectionIn(
            ime,
            "internal fun MainActivity.scheduleImeLiftResidualCheck()",
            "private fun MainActivity.onStageLayoutForIme()",
        )
        assertTrue(
            "残留检查清零 IME 高度后也要重摆",
            residual.contains("placeDirectBar()") && residual.contains("placeKeyboardPanel()"),
        )
        val clear = MainActivitySource.sectionIn(
            ime,
            "internal fun MainActivity.clearImeLift()",
            "/** 收起键盘后的兜底",
        )
        assertTrue(
            "离开画面清零 IME 高度后也要重摆",
            clear.contains("placeDirectBar()") && clear.contains("placeKeyboardPanel()"),
        )
    }

    @Test
    fun `功能键与字母页展开后把展开区滚进视口`() {
        val toggle = MainActivitySource.sectionIn(
            panelView,
            "fun toggleTextPage()",
            "fun functionPageShown()",
        )
        assertTrue("字母页展开后要揭示展开区", toggle.contains("revealPage(textBox)"))
        assertTrue("功能键页展开后要揭示展开区", toggle.contains("revealPage(functionBox)"))
        assertTrue(
            "揭示必须落到面板的 ScrollView（布局后按实际尺寸滚进视口）",
            panelView.contains("requestRectangleOnScreen") && panelView.contains("revealPage"),
        )
        assertTrue(
            "分页切换还要通知宿主重算高度（面板高度只在外框变化时才重量的缺口）",
            panelView.contains("onContentChanged?.invoke()") &&
                dock.contains("onContentChanged = { placeKeyboardPanel() }"),
        )
        assertTrue(
            "面板高度变化后能重新揭示当前展开页（visiblePage → revealVisiblePage）",
            panelView.contains("fun visiblePage(): View?") &&
                panelView.contains("fun revealVisiblePage()") &&
                panelView.contains("bodyScroll?.reveal(target)"),
        )
    }
}
