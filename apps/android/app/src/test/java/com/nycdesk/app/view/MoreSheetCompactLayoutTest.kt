package com.nycdesk.app.view

import android.content.Context
import android.view.View
import androidx.test.core.app.ApplicationProvider
import com.nycdesk.app.CompactDockButton
import com.nycdesk.app.CompactGridLayout
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/**
 * 「更多」抽屉紧凑网格的真实量测（2026-12-30 用户 08:13 指示 1–3）。
 *
 * 纯模型（[SessionDockLayoutTest]）只能证明「320dp 内容宽按 2 列算」；这里让 Android 框架
 * 自己 `measure()` / `layout()`，验收：实际行枚数、行内等宽、触达 ≥48dp、文字 12/11sp、
 * 开关格仍带 Switch。不建真 MainActivity（见 [com.nycdesk.app.support.MainActivitySource]）。
 */
@RunWith(RobolectricTestRunner::class)
class MoreSheetCompactLayoutTest {

    private fun context(): Context = ApplicationProvider.getApplicationContext()

    private fun gridOf(ctx: Context, labels: List<String>, withSwitch: Set<Int> = emptySet()): CompactGridLayout {
        val grid = CompactGridLayout(ctx)
        for ((index, label) in labels.withIndex()) {
            grid.addView(CompactDockButton(ctx, label, withSwitch = index in withSwitch))
        }
        return grid
    }

    private fun layout(grid: View, widthPx: Int) {
        grid.measure(
            View.MeasureSpec.makeMeasureSpec(widthPx, View.MeasureSpec.EXACTLY),
            View.MeasureSpec.makeMeasureSpec(0, View.MeasureSpec.UNSPECIFIED),
        )
        grid.layout(0, 0, grid.measuredWidth, grid.measuredHeight)
    }

    private fun px(ctx: Context, dp: Int): Int =
        UiPalette.px(dp, ctx.resources.displayMetrics.density)


    @Test
    @Config(sdk = [34], qualifiers = "w360dp-h640dp-xxhdpi")
    fun `360dp 竖屏——显示与输入 5 枚排 3+2，行内等宽，每枚 ≥48dp`() {
        val ctx = context()
        assertEquals(3f, ctx.resources.displayMetrics.density, 0.01f)
        val content = px(ctx, 320)
        val gap = px(ctx, UiPalette.GRID_DP)
        val touch = px(ctx, UiPalette.TOUCH_DP)
        val grid = gridOf(ctx, listOf("适应屏幕", "100%", "放大", "缩小", "诊断读数"))
        layout(grid, content)

        assertEquals("网格必须占满可用宽度", content, grid.measuredWidth)
        val firstRowWidth = px(ctx, 104)
        val secondRowWidth = px(ctx, 158)
        for (i in 0..2) {
            val child = grid.getChildAt(i)
            assertEquals("第一行第 $i 枚等宽 104dp", firstRowWidth, child.width)
            assertEquals("第一行第 $i 枚左边界", i * (firstRowWidth + gap), child.left)
            assertTrue("每枚高度 ≥48dp：${child.height}", child.height >= touch)
        }
        for (i in 3..4) {
            val child = grid.getChildAt(i)
            assertEquals("第二行第 $i 枚等宽 158dp", secondRowWidth, child.width)
            assertEquals("第二行第 $i 枚左边界", (i - 3) * (secondRowWidth + gap), child.left)
            assertTrue("每枚高度 ≥48dp：${child.height}", child.height >= touch)
        }
        assertEquals("第一行顶对齐", grid.getChildAt(0).top, grid.getChildAt(1).top)
        assertEquals("第二行顶对齐", grid.getChildAt(3).top, grid.getChildAt(4).top)
        assertEquals(
            "第二行紧接第一行下方（缝 4dp）",
            grid.getChildAt(0).bottom + gap,
            grid.getChildAt(3).top,
        )
        assertEquals(
            "网格高度 = 两行 + 一行缝",
            grid.getChildAt(0).height * 2 + gap,
            grid.measuredHeight,
        )
        // 文字口径：名字 12sp、当前值 11sp。
        val scaled = ctx.resources.displayMetrics.scaledDensity
        val tile = grid.getChildAt(0) as CompactDockButton
        assertEquals("适应屏幕", tile.labelView.text.toString())
        assertEquals(12f * scaled, tile.labelView.textSize, 0.5f)
        assertEquals(11f * scaled, tile.value.textSize, 0.5f)
    }

    @Test
    @Config(sdk = [34], qualifiers = "w320dp-h480dp-xhdpi")
    fun `320dp 小屏——按可用宽度降到 2 枚一行，5 枚排 2+2+1，单枚不拉成整宽`() {
        val ctx = context()
        assertEquals(2f, ctx.resources.displayMetrics.density, 0.01f)
        val content = px(ctx, 280)
        val gap = px(ctx, UiPalette.GRID_DP)
        val touch = px(ctx, UiPalette.TOUCH_DP)
        val grid = gridOf(ctx, listOf("适应屏幕", "100%", "放大", "缩小", "诊断读数"))
        layout(grid, content)

        assertEquals(content, grid.measuredWidth)
        val cell = px(ctx, 138)
        val row0 = grid.getChildAt(0).height
        val row1 = grid.getChildAt(2).height
        val row2 = grid.getChildAt(4).height
        val rowTops = intArrayOf(0, row0 + gap, row0 + gap + row1 + gap)
        for (i in 0..4) {
            val child = grid.getChildAt(i)
            val row = i / 2
            val col = i % 2
            assertEquals("第 $i 枚（2 列）等宽 138dp", cell, child.width)
            assertEquals("第 $i 枚左边界", col * (cell + gap), child.left)
            assertEquals("第 $i 枚顶边（紧接上一行，缝 4dp）", rowTops[row], child.top)
            assertTrue("每枚高度 ≥48dp：${child.height}", child.height >= touch)
            assertTrue("每枚宽度 ≥48dp：${child.width}", child.width >= touch)
        }
        // 最后一行只有一枚时不拉成整宽（仍按 2 列列宽 138dp，右侧留空）。
        assertEquals("第 5 枚不拉成整宽", cell, grid.getChildAt(4).width)
        assertEquals(0, grid.getChildAt(4).left)
        assertEquals(
            "网格高度 = 三行 + 两道缝",
            row0 + row1 + row2 + 2 * gap,
            grid.measuredHeight,
        )
    }

    @Test
    @Config(sdk = [34], qualifiers = "w360dp-h640dp-xxhdpi")
    fun `远端组 4 枚排 2+2，开关格保留 Switch 且整格可点`() {
        val ctx = context()
        val content = px(ctx, 320)
        val gap = px(ctx, UiPalette.GRID_DP)
        val grid = gridOf(
            ctx,
            listOf("隐私屏", "禁用本地键鼠", "隐私屏时静音被控端", "解锁服务"),
            withSwitch = setOf(1, 2),
        )
        layout(grid, content)

        val cell = px(ctx, 158)
        for (i in 0..3) {
            val child = grid.getChildAt(i)
            assertEquals("远端组每枚等宽 158dp", cell, child.width)
            assertEquals("远端组列位置", (i % 2) * (cell + gap), child.left)
            assertTrue("开关格高度 ≥48dp：${child.height}", child.height >= px(ctx, UiPalette.TOUCH_DP))
        }
        assertEquals(
            "远端组两行",
            grid.getChildAt(0).height + gap + maxOf(grid.getChildAt(2).height, grid.getChildAt(3).height),
            grid.measuredHeight,
        )
        val plain = grid.getChildAt(0) as CompactDockButton
        assertNull("普通紧凑按钮不带 Switch", plain.toggle)
        val block = grid.getChildAt(1) as CompactDockButton
        val mute = grid.getChildAt(2) as CompactDockButton
        for (tile in listOf(block, mute)) {
            val sw = tile.toggle
            assertNotNull("开关格必须保留 Switch（状态字段仍由它承载）", sw)
            assertFalse("Switch 自己不接点击（整格点击沿用 NYCD-468）", sw!!.isClickable)
            assertFalse(sw.isFocusable)
            assertTrue("开关格本身可点", tile.isClickable)
        }
        block.value.text = "本地键鼠未禁用（被控端未能拦截）"
        assertEquals("本地键鼠未禁用（被控端未能拦截）", block.value.text.toString())
        mute.value.text = "还没收到被控端的静音状态"
        assertEquals("还没收到被控端的静音状态", mute.value.text.toString())
        assertEquals("解锁服务", (grid.getChildAt(3) as CompactDockButton).labelView.text.toString())
    }
}
