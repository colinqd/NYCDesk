package com.nycdesk.app.view

import android.content.Context
import android.view.View
import android.view.ViewGroup
import android.widget.FrameLayout
import androidx.test.core.app.ApplicationProvider
import com.nycdesk.app.input.KeyboardComposer
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import org.robolectric.annotation.LooperMode

/**
 * 键盘面板在系统输入法弹出后的可见性（NYCD-513）：
 *  * 面板被 55% 高度上限夹住时，展开功能键 / 字母页必须把展开区滚进视口（否则打开后一片空白）；
 *  * 输入法收起时面板随内容高度长高，功能键整块露出、可点；
 *  * 直连键条的四颗修饰键在 360dp 主行的初始视口内（不被裁掉）。
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], qualifiers = "w360dp-h640dp-xhdpi")
@LooperMode(LooperMode.Mode.PAUSED)
class KeyboardPanelImeTest {

    private val density = 2f

    private fun px(dp: Int): Int = (dp * density + 0.5f).toInt()

    private fun context(): Context = ApplicationProvider.getApplicationContext()

    private class Host : KeyboardPanelView.Host {
        val actionKeys = ArrayList<String>()
        override fun onDeliverChunk(chunk: KeyboardComposer.Chunk) = Unit
        override fun onActionKey(key: KeyboardPad.Key) {
            actionKeys.add(key.id)
        }
        override fun onToggleKey(key: KeyboardPad.Key) = Unit
        override fun onDirectMode(enabled: Boolean) = Unit
        override fun onClose() = Unit
        override fun onResetPosition() = Unit
        override fun onDragged(left: Int, top: Int) = Unit
    }

    private class Fixture(val root: FrameLayout, val panel: KeyboardPanelView, val host: Host)

    /**
     * 模拟「系统输入法浮在 stage 上 + 面板高度被 55% 上限夹住」：360×640dp 的 stage，
     * 输入法占 [imeDp] 高，底部让位取「底栏 104dp 与输入法高度」的较大者，与真机同式。
     */
    private fun stage(imeDp: Int = 291, reflowOnContent: Boolean = false, heightDp: Int = 640): Fixture {
        val ctx = context()
        val host = Host()
        val root = FrameLayout(ctx)
        val panel = KeyboardPanelView(ctx).apply {
            this.host = host
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            ).apply { gravity = android.view.Gravity.TOP or android.view.Gravity.START }
        }
        root.addView(panel)
        val imePx = px(imeDp)
        val bottomInset = maxOf(px(104), imePx)
        val visibleHeight = (px(heightDp) - imePx).coerceAtLeast(1)
        panel.bottomInsetPx = { bottomInset }
        val lp = panel.layoutParams as FrameLayout.LayoutParams
        lp.width = px(344)
        panel.layoutParams = lp
        if (reflowOnContent) {
            panel.onContentChanged = { placeLikeActivity(panel, visibleHeight, bottomInset, heightDp) }
        }
        placeLikeActivity(panel, visibleHeight, bottomInset, heightDp)
        relayout(root, heightDp)
        return Fixture(root, panel, host)
    }

    /** 与 Activity 的 placeKeyboardPanel 同式：内容高度按可见区夹 55%，按默认锚点落位。 */
    private fun placeLikeActivity(panel: KeyboardPanelView, visibleHeight: Int, bottomInset: Int, heightDp: Int) {
        val lp = panel.layoutParams as FrameLayout.LayoutParams
        val contentHeight = panel.contentHeightFor(lp.width, visibleHeight)
        lp.height = minOf(contentHeight, KeyboardPad.cappedHeight(contentHeight, visibleHeight))
        panel.layoutParams = lp
        val placed = KeyboardShelf.place(
            KeyboardShelf.DEFAULT,
            KeyboardShelf.Box(lp.width, lp.height),
            KeyboardShelf.Area(px(360), px(heightDp), px(KeyboardShelf.MIN_VISIBLE_DP), bottomInset),
        )
        panel.movePanelTo(placed.left, placed.top)
    }

    private fun relayout(root: FrameLayout, heightDp: Int = 640) {
        root.measure(
            View.MeasureSpec.makeMeasureSpec(px(360), View.MeasureSpec.EXACTLY),
            View.MeasureSpec.makeMeasureSpec(px(heightDp), View.MeasureSpec.EXACTLY),
        )
        root.layout(0, 0, px(360), px(heightDp))
    }

    private fun findViewByText(root: View, text: String): View? {
        if (root is android.widget.TextView && root.text.toString() == text) return root
        if (root is ViewGroup) {
            for (index in 0 until root.childCount) {
                findViewByText(root.getChildAt(index), text)?.let { return it }
            }
        }
        return null
    }

    private fun findScrollView(root: View): android.widget.ScrollView {
        if (root is android.widget.ScrollView) return root
        if (root is ViewGroup) {
            for (index in 0 until root.childCount) {
                val found = runCatching { findScrollView(root.getChildAt(index)) }.getOrNull()
                if (found != null) return found
            }
        }
        error("控件树里没有 ScrollView")
    }

    /** 控件在 ScrollView 视口坐标系里的纵向区间（已扣除当前 scrollY）。 */
    private fun visibleRangeIn(scroll: android.widget.ScrollView, view: View): IntRange {
        var top = 0
        var node: View = view
        val content = scroll.getChildAt(0)
        while (node !== content) {
            top += node.top
            node = node.parent as View
        }
        top += content.top - scroll.scrollY
        return top until (top + view.height)
    }

    @Test
    fun `面板被高度上限夹住时展开功能键必须滚进视口`() {
        val s = stage()
        val scroll = findScrollView(s.panel)
        assertTrue(
            "前置：内容必须高于视口（否则测不到「展开区在视口外」）",
            scroll.getChildAt(0).height > scroll.height,
        )
        // 用户先滚到底，看到并点「功能键 F1–F12 ▾」——这正是真机上按钮只露半截的场景。
        scroll.scrollTo(0, scroll.getChildAt(0).height - scroll.height)
        relayout(s.root)
        s.panel.pad.toggleFunctionPage()
        relayout(s.root)
        assertTrue("功能键页必须已展开", s.panel.pad.functionPageShown())
        for (id in listOf("f1", "f6", "f12")) {
            val range = visibleRangeIn(scroll, s.panel.functionButtons.getValue(id))
            assertTrue(
                "$id 展开后仍在视口外（空白区）：可见区间=$range 视口=0..${scroll.height} " +
                    "scrollY=${scroll.scrollY} 内容高=${scroll.getChildAt(0).height}",
                range.first < scroll.height && range.last > 0,
            )
        }
        s.panel.functionButtons.getValue("f1").performClick()
        assertEquals("展开后 F1 必须可点并回调宿主", listOf("f1"), s.host.actionKeys)
    }

    @Test
    fun `输入法弹出时功能键开关可见且展开后F1到F12滚进视口`() {
        // .217 同比例：360×754dp、IME 291dp → 键盘上方 463dp，55% 上限 254.6dp。
        val s = stage(imeDp = 291, heightDp = 754)
        val scroll = findScrollView(s.panel)
        val toggle = findViewByText(s.panel, "功能键 F1–F12 ▾")
        assertNotNull("面板上必须有「功能键 F1–F12 ▾」开关", toggle)
        val toggleRange = visibleRangeIn(scroll, toggle!!)
        assertTrue(
            "功能键开关必须完整露在视口内（不许只露半截）：$toggleRange 视口=0..${scroll.height} " +
                "scrollY=${scroll.scrollY} 内容高=${scroll.getChildAt(0).height}",
            toggleRange.first >= 0 && toggleRange.last <= scroll.height,
        )
        toggle.performClick()
        relayout(s.root, 754)
        for (id in listOf("f1", "f6", "f12")) {
            val range = visibleRangeIn(scroll, s.panel.functionButtons.getValue(id))
            assertTrue(
                "$id 展开后必须在视口内：$range 视口=0..${scroll.height} scrollY=${scroll.scrollY}",
                range.first < scroll.height && range.last > 0,
            )
        }
    }

    @Test
    fun `输入法收起时展开功能键面板长高并露出全部功能键`() {
        val s = stage(imeDp = 0, reflowOnContent = true)
        val collapsedHeight = s.panel.height
        s.panel.pad.toggleFunctionPage()
        relayout(s.root)
        assertTrue(
            "展开功能键面板必须长高（内容高度变了要重算）：$collapsedHeight → ${s.panel.height}",
            s.panel.height > collapsedHeight,
        )
        val scroll = findScrollView(s.panel)
        for (id in listOf("f1", "f6", "f12")) {
            val range = visibleRangeIn(scroll, s.panel.functionButtons.getValue(id))
            assertTrue("$id 必须在视口内：$range 视口=0..${scroll.height}", range.first >= 0 && range.last <= scroll.height)
        }
        s.panel.pad.toggleFunctionPage()
        relayout(s.root)
        assertEquals("收起后回到原高度", collapsedHeight, s.panel.height)
    }

    @Test
    fun `面板被高度上限夹住时展开字母页必须滚进视口`() {
        val s = stage()
        val scroll = findScrollView(s.panel)
        s.panel.pad.toggleTextPage()
        relayout(s.root)
        val range = visibleRangeIn(scroll, s.panel.pad.textButtons.getValue("ch_1"))
        assertTrue(
            "字母页展开后第一行仍在视口外：可见区间=$range 视口=0..${scroll.height} scrollY=${scroll.scrollY}",
            range.first < scroll.height && range.last > 0,
        )
    }

    @Test
    fun `直连键条四颗修饰键在360dp主行初始视口内`() {
        val bar = ModifierBarView(context())
        val width = px(360)
        bar.measure(
            View.MeasureSpec.makeMeasureSpec(width, View.MeasureSpec.EXACTLY),
            View.MeasureSpec.makeMeasureSpec(0, View.MeasureSpec.UNSPECIFIED),
        )
        bar.layout(0, 0, width, bar.measuredHeight)
        val scroll = bar.getChildAt(0) as android.widget.HorizontalScrollView
        for (id in ModifierBarView.BAR_KEY_IDS) {
            val button = bar.buttons.getValue(id)
            var left = 0
            var node: View = button
            while (node !== scroll.getChildAt(0)) {
                left += node.left
                node = node.parent as View
            }
            left += scroll.getChildAt(0).left - scroll.scrollX
            assertTrue(
                "直连键条 $id 不在初始视口内：left=$left right=${left + button.width} 视口=${scroll.width}",
                left >= 0 && left + button.width <= scroll.width,
            )
            assertEquals("$id 必须可见", View.VISIBLE, button.visibility)
        }
    }
}
