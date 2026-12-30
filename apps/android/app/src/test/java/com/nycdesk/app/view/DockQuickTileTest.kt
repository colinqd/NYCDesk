package com.nycdesk.app.view

import android.content.Context
import android.view.View
import androidx.test.core.app.ApplicationProvider
import com.nycdesk.app.QuickDockTile
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/**
 * 第二行快捷动作块的真实量测与状态渲染（NYCD-486）。
 *
 * 纯模型（[SessionDockTest]）只能证明「隐私屏开 / 左键锁存 / 触摸板模式该高亮」；这里让 Android
 * 框架自己量 48dp 格、并验收 `render(value, active)` 真的把当前值写进小字、把强调色落到文字上。
 * 不建真 MainActivity（见 [com.nycdesk.app.support.MainActivitySource]）。
 */
@RunWith(RobolectricTestRunner::class)
class DockQuickTileTest {

    private fun context(): Context = ApplicationProvider.getApplicationContext()

    @Test
    @Config(sdk = [34], qualifiers = "w360dp-h640dp-xxhdpi")
    fun `快捷动作块按 48dp 格量测，状态高亮与文字随 render 刷新`() {
        val ctx = context()
        assertEquals(3f, ctx.resources.displayMetrics.density, 0.01f)
        val action = SessionDock.quickActions().first { it.id == SessionDock.ROW_PRIVACY }
        val tile = QuickDockTile(ctx, action)
        val cell = UiPalette.px(UiPalette.SLOT_DP, ctx.resources.displayMetrics.density)
        tile.measure(
            View.MeasureSpec.makeMeasureSpec(cell, View.MeasureSpec.EXACTLY),
            View.MeasureSpec.makeMeasureSpec(cell, View.MeasureSpec.EXACTLY),
        )
        assertEquals("快捷动作块必须是 48dp 宽", cell, tile.measuredWidth)
        assertEquals("快捷动作块必须是 48dp 高", cell, tile.measuredHeight)
        assertEquals("名字与抽屉行同源", action.label, tile.labelView.text.toString())
        val scaled = ctx.resources.displayMetrics.scaledDensity
        assertEquals("名字 10sp", 10f * scaled, tile.labelView.textSize, 0.5f)
        assertEquals("状态小字 8sp", 8f * scaled, tile.valueView.textSize, 0.5f)

        tile.render("隐私屏·开", active = true)
        assertEquals("当前值写进小字", "隐私屏·开", tile.valueView.text.toString())
        assertEquals("高亮：名字用强调色", UiPalette.ACCENT_ARGB, tile.labelView.currentTextColor)
        assertEquals("高亮：小字用强调色", UiPalette.ACCENT_ARGB, tile.valueView.currentTextColor)

        tile.render("隐私屏", active = false)
        assertEquals("关掉后小字回到常态", "隐私屏", tile.valueView.text.toString())
        assertEquals("常态：名字用主前景", UiPalette.INK_ARGB, tile.labelView.currentTextColor)
        assertEquals("常态：小字用次前景", UiPalette.INK_MUTED_ARGB, tile.valueView.currentTextColor)
    }

    @Test
    fun `五枚快捷动作的标签与抽屉行同源`() {
        val rows = SessionDock.rows().associateBy { it.id }
        val actions = SessionDock.quickActions()
        assertEquals(5, actions.size)
        for (action in actions) {
            assertEquals(rows.getValue(action.id).label, action.label)
            assertEquals(rows.getValue(action.id).description, action.description)
        }
    }
}
