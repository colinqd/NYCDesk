package com.nycdesk.app.view

import android.content.Context
import android.content.res.Configuration
import android.graphics.Rect
import android.os.Looper
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.FrameLayout
import android.widget.ScrollView
import android.widget.TextView
import androidx.test.core.app.ApplicationProvider
import com.nycdesk.app.input.KeyboardComposer
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.annotation.GraphicsMode
import org.robolectric.annotation.LooperMode
import java.time.Duration

/**
 * 键盘面板在系统输入法弹出后的可见性（NYCD-513）：
 *  * 面板被 55% 高度上限夹住时，展开功能键 / 字母页必须把展开区滚进视口（否则打开后一片空白）；
 *  * 输入法收起时面板随内容高度长高，功能键整块露出、可点；
 *  * 展开功能键后 IME 弹出/收起都会重摆并保持 F1–F12 完整可见；
 *  * 拖动夹取用注入的底部让位（不落进 IME 后面）；
 *  * 大字号/窄屏下分页开关不裁字，可见区极矮时仍留一行键位的滚动视口；
 *  * 直连键条的四颗修饰键在 360dp 主行的初始视口内（不被裁掉）。
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], qualifiers = "w360dp-h640dp-xhdpi")
@GraphicsMode(GraphicsMode.Mode.NATIVE)
@LooperMode(LooperMode.Mode.PAUSED)
class KeyboardPanelImeTest {

    private val density = 2f

    private fun px(dp: Int): Int = (dp * density + 0.5f).toInt()

    private fun context(fontScale: Float = 1f): Context {
        val base = ApplicationProvider.getApplicationContext<Context>()
        if (fontScale == 1f) return base
        val config = Configuration(base.resources.configuration)
        config.fontScale = fontScale
        return base.createConfigurationContext(config)
    }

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

    /**
     * 一个 stage + 面板 + 当前 IME 状态。
     *
     * [applyIme] 模拟 Activity 的 `applyImeHeight → placeKeyboardPanel`：IME 高度落定后重算
     * 底部让位（底栏 104dp 与 IME 取大者）、可见区、面板高度并重摆；测试里显式 `relayout`。
     */
    private inner class Fixture(
        val root: FrameLayout,
        val panel: KeyboardPanelView,
        val host: Host,
        val widthDp: Int,
        val heightDp: Int,
    ) {
        var imeDp: Int = 0
            private set

        fun applyIme(newImeDp: Int) {
            imeDp = newImeDp
            place()
            relayout(root, heightDp, widthDp)
        }

        fun place() {
            val imePx = px(imeDp)
            val bottomInset = maxOf(px(104), imePx)
            val visibleHeight = (px(heightDp) - imePx).coerceAtLeast(1)
            panel.bottomInsetPx = { bottomInset }
            placeLikeActivity(panel, visibleHeight, bottomInset, heightDp, widthDp)
        }
    }

    /**
     * 模拟「系统输入法浮在 stage 上 + 面板高度被 55% 上限夹住」：stage 宽 [widthDp]、
     * 高 [heightDp]，输入法占 [imeDp] 高，与真机同式。
     */
    private fun stage(
        imeDp: Int = 291,
        reflowOnContent: Boolean = false,
        heightDp: Int = 640,
        widthDp: Int = 360,
        fontScale: Float = 1f,
    ): Fixture {
        val ctx = context(fontScale)
        val host = Host()
        val root = FrameLayout(ctx)
        val panel = KeyboardPanelView(ctx).apply {
            this.host = host
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            ).apply { gravity = Gravity.TOP or Gravity.START }
        }
        root.addView(panel)
        val lp = panel.layoutParams as FrameLayout.LayoutParams
        lp.width = px(widthDp - 16)
        panel.layoutParams = lp
        val fixture = Fixture(root, panel, host, widthDp, heightDp)
        if (reflowOnContent) panel.onContentChanged = { fixture.place() }
        fixture.applyIme(imeDp)
        return fixture
    }

    /** 与 Activity 的 placeKeyboardPanel 同式：内容高度按可见区算兜底高度，按默认锚点落位。 */
    private fun placeLikeActivity(
        panel: KeyboardPanelView,
        visibleHeight: Int,
        bottomInset: Int,
        heightDp: Int,
        widthDp: Int,
    ) {
        val lp = panel.layoutParams as FrameLayout.LayoutParams
        val contentHeight = panel.contentHeightFor(lp.width, visibleHeight)
        val height = KeyboardPad.panelHeightPx(contentHeight, visibleHeight, density)
        val resized = lp.height != height
        lp.height = height
        panel.layoutParams = lp
        if (resized) panel.revealVisiblePage()
        val placed = KeyboardShelf.place(
            KeyboardShelf.DEFAULT,
            KeyboardShelf.Box(lp.width, lp.height),
            KeyboardShelf.Area(px(widthDp), px(heightDp), px(KeyboardShelf.MIN_VISIBLE_DP), bottomInset),
        )
        panel.movePanelTo(placed.left, placed.top)
    }

    private fun relayout(root: FrameLayout, heightDp: Int = 640, widthDp: Int = 360) {
        root.measure(
            View.MeasureSpec.makeMeasureSpec(px(widthDp), View.MeasureSpec.EXACTLY),
            View.MeasureSpec.makeMeasureSpec(px(heightDp), View.MeasureSpec.EXACTLY),
        )
        root.layout(0, 0, px(widthDp), px(heightDp))
    }

    private fun findViewByText(root: View, text: String): View? {
        if (root is TextView && root.text.toString() == text) return root
        if (root is ViewGroup) {
            for (index in 0 until root.childCount) {
                findViewByText(root.getChildAt(index), text)?.let { return it }
            }
        }
        return null
    }

    private fun findScrollView(root: View): ScrollView {
        if (root is ScrollView) return root
        if (root is ViewGroup) {
            for (index in 0 until root.childCount) {
                val found = runCatching { findScrollView(root.getChildAt(index)) }.getOrNull()
                if (found != null) return found
            }
        }
        error("控件树里没有 ScrollView")
    }

    /** 控件在 ScrollView 视口坐标系里的半开纵向区间 [top, bottom)（已扣除当前 scrollY）。 */
    private fun visibleRangeIn(scroll: ScrollView, view: View): Pair<Int, Int> {
        var top = 0
        var node: View = view
        val content = scroll.getChildAt(0)
        while (node !== content) {
            top += node.top
            node = node.parent as View
        }
        top += content.top - scroll.scrollY
        return top to (top + view.height)
    }

    /** 完整可见：上下边都落在视口内，1px 都不许裁。 */
    private fun assertFullyVisible(scroll: ScrollView, view: View, label: String) {
        assertTrue("$label 没有量测/布局（height=${view.height}）", view.height > 0)
        val (top, bottom) = visibleRangeIn(scroll, view)
        assertTrue(
            "$label 必须完整露在视口内（不许只露半截）：可见=$top..$bottom 视口=0..${scroll.height} " +
                "scrollY=${scroll.scrollY} 内容高=${scroll.getChildAt(0).height}",
            top >= 0 && bottom <= scroll.height,
        )
    }

    private fun assertAllFunctionsVisible(s: Fixture, label: String) {
        val scroll = findScrollView(s.panel)
        assertEquals("功能键应当有 12 颗", 12, s.panel.functionButtons.size)
        for ((id, button) in s.panel.functionButtons) assertFullyVisible(scroll, button, "$label $id")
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
        assertAllFunctionsVisible(s, "展开后")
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
        assertFullyVisible(scroll, toggle!!, "功能键开关")
        toggle.performClick()
        relayout(s.root, 754)
        assertAllFunctionsVisible(s, "IME 弹出展开后")
    }

    @Test
    fun `展开后输入框光标平滑滚动不许覆盖本帧揭示`() {
        // 真机 Android 13：EditText 在 onPreDraw 里 bringPointIntoView，对光标矩形发非立即滚动，
        // 把刚滚进视口的 F7–F12 又拉回顶部（只露 13px）。同帧必须忽略，下一帧恢复光标跟随。
        val s = stage(imeDp = 291, heightDp = 754)
        val scroll = findScrollView(s.panel)
        s.panel.pad.toggleFunctionPage()
        relayout(s.root, 754)
        assertAllFunctionsVisible(s, "展开后")
        val revealedY = scroll.scrollY
        assertTrue("前置：揭示必须滚动（scrollY=$revealedY）", revealedY > 0)
        val field = s.panel.field
        val cursor = Rect(42, 0, 46, 74)
        val handled = scroll.requestChildRectangleOnScreen(field, cursor, false)
        assertEquals("揭示同帧的光标平滑滚动必须被忽略", false, handled)
        assertEquals("揭示同帧 scrollY 不许被光标滚动改写", revealedY, scroll.scrollY)
        assertAllFunctionsVisible(s, "光标请求后")
        shadowOf(Looper.getMainLooper()).idleFor(Duration.ofMillis(50))
        val afterFrame = scroll.requestChildRectangleOnScreen(field, cursor, false)
        assertTrue("下一帧恢复光标跟随（requestChildRectangleOnScreen 应处理）", afterFrame)
        shadowOf(Looper.getMainLooper()).idleFor(Duration.ofSeconds(1))
        assertEquals("下一帧光标跟随可把视口滚回输入框", 0, scroll.scrollY)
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
        assertAllFunctionsVisible(s, "IME 收起展开后")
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
        assertTrue("字母页展开后必须滚动（展开区原本在视口外）", scroll.scrollY > 0)
        assertFullyVisible(scroll, s.panel.pad.textButtons.getValue("ch_1"), "字母页首行")
    }

    @Test
    fun `展开功能键后输入法弹出与收起都保持F1到F12完整可见`() {
        val s = stage(imeDp = 0, reflowOnContent = true, heightDp = 754)
        s.panel.pad.toggleFunctionPage()
        relayout(s.root, 754)
        assertAllFunctionsVisible(s, "IME 收起展开后")
        val expandedHeight = s.panel.height

        s.applyIme(291)
        assertTrue(
            "IME 弹出后面板必须被 55% 上限夹矮：$expandedHeight → ${s.panel.height}",
            s.panel.height < expandedHeight,
        )
        assertAllFunctionsVisible(s, "IME 弹出后")
        val lp = s.panel.layoutParams as FrameLayout.LayoutParams
        assertTrue(
            "面板底边必须留在 IME 上沿之上：bottom=${lp.topMargin + s.panel.height}",
            lp.topMargin + s.panel.height <= px(754) - px(291),
        )

        s.applyIme(0)
        assertEquals("IME 收起后面板长回内容高度", expandedHeight, s.panel.height)
        assertAllFunctionsVisible(s, "IME 再次收起后")
    }

    @Test
    fun `拖动夹取用注入的底部让位不落进系统输入法`() {
        val withIme = stage(imeDp = 291, heightDp = 754)
        withIme.panel.movePanelTo(100000, 100000)
        val lpIme = withIme.panel.layoutParams as FrameLayout.LayoutParams
        assertEquals("右边夹在父容器内", px(360) - px(344), lpIme.leftMargin)
        assertEquals(
            "面板底边必须停在 IME 上沿",
            px(754) - px(291),
            lpIme.topMargin + withIme.panel.height,
        )
        withIme.panel.movePanelTo(-100000, -100000)
        val upIme = withIme.panel.layoutParams as FrameLayout.LayoutParams
        assertEquals("左边夹在父容器内", 0, upIme.leftMargin)
        assertEquals("上边夹在父容器内", 0, upIme.topMargin)

        val noIme = stage(imeDp = 0, heightDp = 640)
        noIme.panel.movePanelTo(100000, 100000)
        val lpNoIme = noIme.panel.layoutParams as FrameLayout.LayoutParams
        assertEquals(
            "IME 收起时底部让位回到底栏 104dp",
            px(640) - px(104),
            lpNoIme.topMargin + noIme.panel.height,
        )
    }

    @Test
    fun `大字号与窄屏下分页开关不裁字`() {
        for (fontScale in listOf(1.7f, 2.0f)) {
            for (widthDp in listOf(300, 320)) {
                // 高度足够高（900dp）：这里只测横向文字适配，不让 55% 高度上限把底部开关裁掉。
                val s = stage(imeDp = 0, widthDp = widthDp, fontScale = fontScale, heightDp = 900)
                val scroll = findScrollView(s.panel)
                for (label in listOf("字母键盘 ⌨ ▾", "功能键 F1–F12 ▾")) {
                    val toggle = findViewByText(s.panel, label) as? TextView
                        ?: error("fs=$fontScale w=$widthDp 找不到分页开关「$label」")
                    val layout = toggle.layout ?: error("fs=$fontScale w=$widthDp「$label」没有布局")
                    assertEquals("fs=$fontScale w=$widthDp「$label」折行了", 1, layout.lineCount)
                    assertEquals(
                        "fs=$fontScale w=$widthDp「$label」被省略号截断",
                        0,
                        layout.getEllipsisCount(0),
                    )
                    val need = toggle.paint.measureText(label)
                    val room = toggle.width - toggle.paddingLeft - toggle.paddingRight
                    assertTrue(
                        "fs=$fontScale w=$widthDp「$label」需要 ${need}px，只有 ${room}px（字号 ${toggle.textSize}px）",
                        need <= room + 0.5f,
                    )
                    val floor = KeyboardPad.MIN_TOGGLE_SP * s.panel.resources.displayMetrics.scaledDensity
                    assertTrue(
                        "fs=$fontScale w=$widthDp「$label」被缩到下限以下：${toggle.textSize}px < $floor",
                        toggle.textSize >= floor - 0.5f,
                    )
                    assertFullyVisible(scroll, toggle, "fs=$fontScale w=$widthDp「$label」")
                }
            }
        }
    }

    @Test
    fun `可见区极矮时面板仍保留一行键位的滚动视口`() {
        // 横屏/分屏 + 高输入法：可见区只剩 100dp（200px），55% 只有 110px < 固定 chrome 120px。
        val s = stage(imeDp = 540, heightDp = 640, reflowOnContent = true)
        val scroll = findScrollView(s.panel)
        assertTrue(
            "兜底后滚动视口至少一行键位（含行上缝）：${scroll.height}px",
            scroll.height >= px(UiPalette.CONTROL_DP + KeyboardPad.GAP_DP),
        )
        s.panel.pad.toggleFunctionPage()
        relayout(s.root)
        assertFullyVisible(scroll, s.panel.functionButtons.getValue("f1"), "极矮可见区展开后 F1")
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
