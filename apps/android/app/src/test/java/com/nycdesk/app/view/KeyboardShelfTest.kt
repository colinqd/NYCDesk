package com.nycdesk.app.view

import org.junit.Assert.*
import org.junit.Test

/**
 * 键盘面板「能拖、拖不出屏幕、位置记得住」（COL-265 第二封任务书）的纯逻辑单测。
 *
 * 这三条在真机上只能靠手拖发现：拖一下松手看它跳不跳、拖到边上看还在不在、杀进程再开看
 * 回不回原位。所以判据全部放在这里 —— 视图层的 `KeyboardPanelView` 与主界面只负责调用。
 */
class KeyboardShelfTest {

    private val minVisible = 48
    private val bottomInset = 56

    private fun area(w: Int = 360, h: Int = 640) = KeyboardShelf.Area(w, h, minVisible, bottomInset)

    private fun box(w: Int, h: Int) = KeyboardShelf.Box(w, h)

    // ---------- 夹取 ----------

    @Test
    fun `放得下时整块留在可视区内`() {
        val range = KeyboardShelf.horizontalRange(box(344, 240), area())
        assertEquals(0, range.low)
        assertEquals(16, range.high)
    }

    @Test
    fun `拖出屏幕会被夹到至少留 48dp 可见`() {
        // 面板比可视区还宽（横屏/分屏 + 高输入法时常见）：两档都要保证「露出来的那段 ≥ 48dp」。
        val oversize = KeyboardShelf.horizontalRange(box(500, 700), area())
        assertEquals("左边最多拖到只露 48dp", -452, oversize.low)
        assertEquals("右边最多拖到只露 48dp", 312, oversize.high)
        // 可见宽度 = min(可视区右沿, 面板右沿) − max(0, 面板左沿)
        assertEquals("左极限时露出的宽度", minVisible, (oversize.low + 500).coerceAtMost(360) - 0)
        assertEquals("右极限时露出的宽度", minVisible, 360 - oversize.high)

        val vertical = KeyboardShelf.verticalRange(box(500, 700), area(h = 400))
        assertTrue("上极限必须能露出 48dp", vertical.low <= minVisible - 700)
        assertTrue("下极限必须能露出 48dp", vertical.high <= 400 - minVisible)
    }

    @Test
    fun `默认位置落在底部居中且躲开底栏`() {
        val pos = KeyboardShelf.place(KeyboardShelf.DEFAULT, box(344, 240), area())
        assertEquals((360 - 344) / 2, pos.left)
        assertEquals("底边要压在底栏上方的缝里", 640 - bottomInset - 240, pos.top)
    }

    @Test
    fun `锚点与像素互逆：松手不会跳一下`() {
        val cases = listOf(
            Triple(0, 0, 344 to 240),
            Triple(12, 300, 344 to 240),
            Triple(-30, -120, 500 to 700),
            Triple(300, 380, 500 to 700),
        )
        for ((left, top, size) in cases) {
            val (w, h) = size
            val anchor = KeyboardShelf.normalize(
                left, top, box(w, h), area(),
                previous = ToolbarAnchor(0.2, 0.3, collapsed = true),
            )
            val back = KeyboardShelf.place(anchor, box(w, h), area())
            assertEquals("x 反解回不来：$left", left, back.left)
            assertEquals("y 反解回不来：$top", top, back.top)
            assertTrue("收起态是别的状态，不该被拖动改掉", anchor.collapsed)
        }
    }

    @Test
    fun `高度有上限：不超过可视区的一半多一点`() {
        assertEquals(600, KeyboardPad.cappedHeight(600, 1280))
        val capped = KeyboardPad.cappedHeight(900, 400)
        assertEquals((400 * KeyboardPad.MAX_HEIGHT_FRACTION).toInt(), capped)
        assertTrue("输入法弹出后 400px 高的可视区里，面板不许超过它的 55%", capped < 400)
    }

    @Test
    fun `可见区极矮时面板高度兜底到 chrome 加一行而不是只剩标题`() {
        // 横屏/分屏 + 高输入法：可见区 200px，55% 只有 110px，低于固定 chrome 60dp（density=2 时 120px）。
        val floor = (KeyboardPad.CHROME_DP + UiPalette.CONTROL_DP + KeyboardPad.GAP_DP) * 2
        val height = KeyboardPad.panelHeightPx(contentPx = 1000, visibleHeightPx = 200, density = 2f)
        assertEquals("兜底为 chrome + 一行键位（含行上缝）", floor, height)
        assertTrue(
            "滚动区至少完整露出一行键位",
            height - KeyboardPad.CHROME_DP * 2 >= (UiPalette.CONTROL_DP + KeyboardPad.GAP_DP) * 2,
        )
        assertEquals("兜底不超过可见区本身", 100, KeyboardPad.panelHeightPx(1000, 100, 2f))
        assertEquals("内容本来就矮时不被兜底抬高", 80, KeyboardPad.panelHeightPx(80, 200, 2f))
        assertEquals(
            "可见区正常时仍是 55% 上限",
            (926 * KeyboardPad.MAX_HEIGHT_FRACTION).toInt(),
            KeyboardPad.panelHeightPx(1000, 926, 2f),
        )
    }

    @Test
    fun `输入法浮层时底部让位取底栏与IME的较大者`() {
        assertEquals("IME 收起：只让底栏", 364, KeyboardShelf.bottomInsetPx(364, 0))
        assertEquals("IME 浮在 stage 上：让 IME", 1020, KeyboardShelf.bottomInsetPx(364, 1020))
        assertEquals("IME 比底栏矮：仍让底栏", 364, KeyboardShelf.bottomInsetPx(364, 120))
        assertEquals("浮层与 adjustResize 两种系统行为得到同一个可见高度", 1620, KeyboardShelf.visibleHeightPx(2640, 1020))
        assertEquals(1620, KeyboardShelf.visibleHeightPx(1620, 0))
        assertEquals("坏值不许算出负高度", 0, KeyboardShelf.visibleHeightPx(100, 500))
        assertEquals(0, KeyboardShelf.visibleHeightPx(0, 0))
    }

    @Test
    fun `输入法浮层时面板默认位置整体落在键盘上沿之上`() {
        // 与 .217 同比例：stage 1216×2640、IME 高 1020、面板 1160×891（键盘上方 1620 的 55%）。
        val ime = 1020
        val area = KeyboardShelf.Area(1216, 2640, 48 * 3, KeyboardShelf.bottomInsetPx(364, ime))
        val box = KeyboardShelf.Box(1160, 891)
        val pos = KeyboardShelf.place(KeyboardShelf.DEFAULT, box, area)
        assertEquals("默认贴键盘上沿", 2640 - ime - 891, pos.top)
        assertTrue("面板底边不许伸进 IME：bottom=${pos.top + box.height}", pos.top + box.height <= 2640 - ime)
    }

    // ---------- 持久化与复位 ----------

    @Test
    fun `位置编码解码后原样回来`() {
        val anchor = KeyboardShelf.normalize(120, 80, box(344, 240), area())
        val decoded = KeyboardShelf.decode(anchor.encode())
        assertEquals(anchor.xFraction, decoded.xFraction, 0.001)
        assertEquals(anchor.yFraction, decoded.yFraction, 0.001)
        val back = KeyboardShelf.place(decoded, box(344, 240), area())
        assertEquals(KeyboardShelf.place(anchor, box(344, 240), area()), back)
    }

    @Test
    fun `坏值回落到默认位置而不是把面板丢掉`() {
        assertEquals(KeyboardShelf.DEFAULT, KeyboardShelf.decode(null))
        assertEquals(KeyboardShelf.DEFAULT, KeyboardShelf.decode(""))
        assertEquals(KeyboardShelf.DEFAULT, KeyboardShelf.decode("乱码,乱码,乱码"))
        assertEquals(KeyboardShelf.DEFAULT, KeyboardShelf.decode("NaN,Infinity,1"))
        val pos = KeyboardShelf.place(KeyboardShelf.decode("NaN,Infinity,1"), box(344, 240), area())
        val default = KeyboardShelf.place(KeyboardShelf.DEFAULT, box(344, 240), area())
        assertEquals(default, pos)
    }

    @Test
    fun `复位回到默认锚点`() {
        val moved = KeyboardShelf.normalize(0, 0, box(344, 240), area())
        assertFalse("拖动之后不该还在默认位置", moved.xFraction == KeyboardShelf.DEFAULT.xFraction)
        // 复位就是把锚点写回默认值：界面只调一次 place，不另存一份「原始位置」。
        val afterReset = KeyboardShelf.place(KeyboardShelf.DEFAULT, box(344, 240), area())
        val dragged = KeyboardShelf.place(moved, box(344, 240), area())
        assertFalse("拖动前后位置必须不同", afterReset == dragged)
    }

    // ---------- 拖动判定 ----------

    @Test
    fun `阈值内不算拖动：点按照常落到按键上`() {
        val drag = KeyboardDrag(slopPx = 8f)
        drag.down(rawX = 100f, rawY = 100f, left = 40, top = 300)
        assertFalse("5dp 内的抖动不许触发拖动", drag.justExceeded(105f, 103f))
        assertFalse(drag.justExceeded(103f, 100f))
        assertFalse("没越过阈值，松手也不能当成拖动", drag.up())
    }

    @Test
    fun `拖 100dp 面板跟手 100dp`() {
        val drag = KeyboardDrag(slopPx = 8f)
        drag.down(rawX = 100f, rawY = 100f, left = 40, top = 300)
        assertTrue("越过阈值要接管手势", drag.justExceeded(108.5f, 100f))
        val (left, top) = drag.position(rawX = 200f, rawY = 100f)
        assertEquals("横向必须正好跟手 100dp", 140, left)
        assertEquals(300, top)
        assertTrue("松手要报告「这次是拖动，不是点击」", drag.up())
    }

    @Test
    fun `越过阈值的第一次之后不再重复接管`() {
        val drag = KeyboardDrag(slopPx = 8f)
        drag.down(0f, 0f, left = 10, top = 10)
        assertTrue(drag.justExceeded(20f, 0f))
        assertFalse("已经在拖，不该每次都返回「刚越过」", drag.justExceeded(40f, 0f))
        assertEquals("起点 left=10 再走 50dp", 60, drag.position(50f, 0f).first)
    }

    @Test
    fun `系统收走手势时不触发点击`() {
        val drag = KeyboardDrag(slopPx = 8f)
        drag.down(0f, 0f, left = 0, top = 0)
        drag.justExceeded(30f, 0f)
        drag.cancel()
        assertFalse(drag.up())
        assertFalse("取消之后新的按下必须重新判定", drag.justExceeded(100f, 100f))
    }
}
