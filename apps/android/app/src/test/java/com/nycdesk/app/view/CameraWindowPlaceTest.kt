package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 摄像头浮窗的几何与持久化（NYCD-263 第二条：用户「不是浮动的可移动，也不能进行缩放，所以显示不全」）。
 *
 * 四条判据各自都有用例：动了要动到、缩放不改比例、越界必须拉回、持久化的坏值要能兜住。
 * 夹具里的 1080x2000 = 主流竖屏；标题条 80px（28dp @2.75）。
 */
class CameraWindowPlaceTest {

    private val boundsW = 1080
    private val boundsH = 2000
    private val barPx = 80
    private val aspect = 4f / 3f
    private val viewport = CameraViewport(boundsW, boundsH, aspect, barPx)

    private fun rect(place: CameraWindowPlace) =
        CameraWindowLayout.rect(place, viewport)

    @Test
    fun `拖动改变位置且永远留在可视区内`() {
        val start = CameraWindowLayout.defaultPlace()
        val before = rect(start)

        val moved = CameraWindowLayout.drag(start, 60, -40, viewport)
        val after = rect(moved)
        assertEquals("横向拖动要真的移动 60px", before.left + 60, after.left)
        assertEquals("纵向拖动要真的移动 -40px", before.top - 40, after.top)

        // 往右下拖到天边：右/下边缘必须正好贴住可视区，不许出去。
        val pushed = CameraWindowLayout.drag(start, 99_999, 99_999, viewport)
        val edge = rect(pushed)
        assertEquals("右边缘贴住可视区", boundsW, edge.left + edge.width)
        assertEquals("下边缘贴住可视区", boundsH, edge.top + edge.height)
        assertTrue("位置必须是非负的", edge.left >= 0 && edge.top >= 0)

        // 往左上拖到天边：左/上边缘贴 0。
        val back = CameraWindowLayout.drag(CameraWindowLayout.defaultPlace(), -99_999, -99_999, viewport)
        val corner = rect(back)
        assertEquals(0, corner.left)
        assertEquals(0, corner.top)
    }

    @Test
    fun `pinch 改变尺寸但宽高比不变且受上下限约束`() {
        val start = CameraWindowLayout.defaultPlace()
        val before = rect(start)

        val bigger = CameraWindowLayout.scale(start, 1.6f, viewport)
        val after = rect(bigger)
        assertTrue("放大后必须更大", after.width > before.width)
        // 画面部分的高宽比必须仍是 4:3（标题条单独加在下面）。
        val pictureHeight = after.height - barPx
        assertEquals(aspect, after.width.toFloat() / pictureHeight, 0.02f)

        // 缩到极小：落在最小宽度上，不会被压成一条线。
        val tiny = CameraWindowLayout.scale(start, 0.01f, viewport)
        val small = rect(tiny)
        assertEquals(
            (CameraWindowLayout.MIN_WIDTH_FRACTION * boundsW).toInt(),
            small.width,
        )

        // 放到极大：封顶，且仍在可视区内。
        val huge = CameraWindowLayout.scale(start, 99f, viewport)
        val large = rect(huge)
        assertTrue("宽度不得超过上限", large.width <= (CameraWindowLayout.MAX_WIDTH_FRACTION * boundsW).toInt() + 1)
        assertTrue("放大后右边缘不许出界", large.left + large.width <= boundsW)
        assertTrue("放大后下边缘不许出界", large.top + large.height <= boundsH)
    }

    @Test
    fun `持久化的比例能原样读回而坏值退回默认`() {
        val saved = CameraWindowPlace(0.12f, 0.34f, 0.5f)
        val loaded = CameraWindowLayout.decode(saved.leftFraction, saved.topFraction, saved.widthFraction)
        assertEquals(saved.leftFraction, loaded.leftFraction, 0.0001f)
        assertEquals(saved.topFraction, loaded.topFraction, 0.0001f)
        assertEquals(saved.widthFraction, loaded.widthFraction, 0.0001f)

        // 手改过的配置 / 旧版本残留：NaN、负数、超上限都必须兜住，不许让窗口消失。
        for (bad in listOf(
            CameraWindowLayout.decode(Float.NaN, 0.2f, 0.4f),
            CameraWindowLayout.decode(-3f, 99f, 88f),
            CameraWindowLayout.decode(0.2f, 0.2f, 0f),
        )) {
            assertFalse("坏值不许产生 NaN", bad.leftFraction.isNaN() || bad.widthFraction.isNaN())
            assertTrue("宽度必须在上限内", bad.widthFraction in CameraWindowLayout.MIN_WIDTH_FRACTION..CameraWindowLayout.MAX_WIDTH_FRACTION)
            assertTrue("位置必须是非负比例", bad.leftFraction >= 0f && bad.topFraction >= 0f)
        }
    }

    @Test
    fun `默认位置就在可视区内`() {
        val r = rect(CameraWindowLayout.defaultPlace())
        assertFalse("默认位置必须量得出来", r.isEmpty)
        assertTrue(r.left >= 0 && r.top >= 0)
        assertTrue("默认位置不许出界", r.left + r.width <= boundsW && r.top + r.height <= boundsH)
    }
    @Test
    fun `横屏放大时同时受高度约束不遮出可视区`() {
        val landscape = CameraViewport(width = 1920, height = 900, aspect = 4f / 3f, barPx = 80)
        val enlarged = CameraWindowLayout.scale(CameraWindowLayout.defaultPlace(), 99f, landscape)
        val rect = CameraWindowLayout.rect(enlarged, landscape)

        assertTrue("放大后的宽度不能超过横向边界", rect.left + rect.width <= landscape.width)
        assertTrue("放大后的高度不能超过纵向边界", rect.top + rect.height <= landscape.height)
        assertTrue("标题栏必须完整留在可视区", rect.height <= landscape.height)
        assertEquals(
            "高度约束下的最大宽度由可用高度和 4:3 比例决定",
            ((landscape.height - landscape.barPx) * landscape.aspect).toInt(),
            rect.width,
        )
    }

    @Test
    fun `超矮可视区仍不会产生越界窗口`() {
        val short = CameraViewport(width = 1200, height = 260, aspect = 4f / 3f, barPx = 80)
        val enlarged = CameraWindowLayout.scale(CameraWindowLayout.defaultPlace(), 99f, short)
        val rect = CameraWindowLayout.rect(enlarged, short)

        assertTrue(rect.left >= 0 && rect.top >= 0)
        assertTrue(rect.left + rect.width <= short.width)
        assertTrue(rect.top + rect.height <= short.height)
    }

}
