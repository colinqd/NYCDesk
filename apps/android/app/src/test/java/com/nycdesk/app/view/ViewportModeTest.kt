package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 「默认整帧，裁剪只在带宽不足且用户静止时」这条契约（2026-12-05 真机「拖放显示不全」）。
 *
 * 现场形态：缩放/平移时主控端把 **crop 视口**发给被控端，被控端只发那一块；用户一平移，
 * 新露出来的桌面区域**根本还没被编码过**，要等一次 `viewport_out → ack → 强制 IDR` 的往返
 * （现场中继 RTT 869 ms）才有内容 —— 拖动的那段时间里那块是空的。
 *
 * 两条判据在这里钉死：
 *   1. 默认上报是**整块桌面**：平移/缩放不动线上窗口（一个新包都不用发，也就没有往返）；
 *   2. 裁剪态切回整帧的那一段（帧还在路上）**冻结几何**：视口里每个像素都还是上一帧的
 *      同一个像素，不许出现背景色。第 2 条的反面（不冻结会怎样）也单独钉了一条，
 *      否则"冻结"这件事没有一个到了自己身上必须变红的输入。
 */
class ViewportModeTest {

    private val box = 1260.0 to 2200.0

    private fun viewport(desktopWidth: Int = 1920, desktopHeight: Int = 1080) =
        RemoteViewport().apply { setRemoteSize(desktopWidth, desktopHeight) }

    /** 缩放 [factor] 倍（锚点取画面中心），返回同一个实例。 */
    private fun RemoteViewport.zoom(factor: Double): RemoteViewport {
        val base = fit(box.first, box.second)
        applyPinch(
            box.first, box.second,
            base.offsetX + base.contentWidth / 2.0,
            base.offsetY + base.contentHeight / 2.0,
            factor,
        )
        return this
    }

    /**
     * **空洞判据**：视口里看不到别人的桌面区域（= 可视矩形落在手上这一帧的 `source` 之内）。
     *
     * 为什么不写成"画面矩形盖满控件"：黑边是**桌面之外**的地方，本来就该是背景色，把它算成
     * 空洞会让每一条用例先假红一次（1260×2200 的竖屏里 16:9 的桌面在 2x 下也铺不满纵向）。
     * 用户说的"缺口"是桌面内那块被露出、却没有像素的地方 —— 那正是"可视矩形跑到 source 外面"。
     */
    private fun RemoteViewport.holeFree(): Boolean {
        val visible = visibleRect(box.first, box.second)
        val shown = source
        val eps = 1e-9
        return visible.left >= shown.left - eps && visible.top >= shown.top - eps &&
            visible.left + visible.width <= shown.left + shown.width + eps &&
            visible.top + visible.height <= shown.top + shown.height + eps
    }

    // ---- CropPolicy：两个条件缺一不可 ----

    @Test
    fun `默认整帧：没有目标码率就不裁`() {
        val decision = CropPolicy.decide(idleMs = 60_000, targetKbps = 0)
        assertEquals(ViewportMode.Full, decision.mode)
        assertEquals("no_target", decision.reason)
    }

    @Test
    fun `带宽够就不裁，静止多久都一样`() {
        assertEquals(ViewportMode.Full, CropPolicy.decide(60_000, CropPolicy.FULL_FRAME_MIN_KBPS).mode)
        assertEquals(ViewportMode.Full, CropPolicy.decide(600_000, 6000).mode)
        assertEquals("bandwidth_ok", CropPolicy.decide(600_000, 6000).reason)
    }

    @Test
    fun `带宽不够但用户还在动，不裁`() {
        val decision = CropPolicy.decide(CropPolicy.IDLE_FOR_CROP_MS - 1, 1200)
        assertEquals(ViewportMode.Full, decision.mode)
        assertEquals("active", decision.reason)
    }

    @Test
    fun `带宽不够且静止够了，才裁`() {
        val decision = CropPolicy.decide(CropPolicy.IDLE_FOR_CROP_MS, 1200)
        assertEquals(ViewportMode.Cropped, decision.mode)
        assertTrue(decision.cropped)
        assertEquals("idle_low_bandwidth", decision.reason)
    }

    // ---- 上报：默认整帧 ----

    @Test
    fun `默认上报是整块桌面，1x 时像素与可视区一致`() {
        val report = viewport().report(box.first, box.second)!!
        assertEquals(ViewportMode.Full, report.mode)
        assertFalse(report.cropped)
        assertEquals(0, report.left)
        assertEquals(0, report.top)
        assertEquals(10000, report.width)
        assertEquals(10000, report.height)
        // 1x 适应窗口时可视区就是整块桌面：整帧的像素与可见像素逐值相同（升级不改变稳态）。
        assertEquals(1260, report.devicePxWidth)
        assertEquals(709, report.devicePxHeight)
    }

    @Test
    fun `放大 2x 时整帧按用户看的密度要像素，上限是桌面自己的像素`() {
        val report = viewport().zoom(2.0).report(box.first, box.second)!!
        assertEquals(ViewportMode.Full, report.mode)
        // 可视区占桌面的 1/2 宽、全高：整块桌面在同样的密度下就是 1920x1080（正好是桌面本身）。
        assertEquals(1920, report.devicePxWidth)
        assertEquals(1080, report.devicePxHeight)
    }

    @Test
    fun `整帧模式下平移不前移动线上窗口：没有往返，就没有空洞`() {
        val vp = viewport().zoom(2.0)
        val before = vp.report(box.first, box.second, ViewportMode.Full)!!
        assertTrue(vp.applyPan(box.first, box.second, 240.0, 0.0))
        val after = vp.report(box.first, box.second, ViewportMode.Full)!!
        assertEquals("整帧模式下平移不该改变线上窗口", before, after)
        // 而且平移之后视口里每一个点都还在这一帧里 —— 平移只是换一块采样，没有一块是空的。
        assertTrue("整帧模式下平移不该露出空洞", vp.holeFree())
    }

    @Test
    fun `裁剪模式下平移必须前移窗口（这正是它该付的往返）`() {
        val vp = viewport().zoom(2.0)
        val before = vp.report(box.first, box.second, ViewportMode.Cropped)!!
        assertEquals(ViewportMode.Cropped, before.mode)
        assertTrue(vp.applyPan(box.first, box.second, 240.0, 0.0))
        val after = vp.report(box.first, box.second, ViewportMode.Cropped)!!
        // 内容跟手（右拖 → 画面右移）意味着看到的是更靠左的那一块，所以 left 变小。
        assertTrue("裁剪窗口必须跟着平移走", after.left < before.left)
    }

    // ---- 空洞判据：crop → 平移 → 新块还没到 ----

    @Test
    fun `裁剪切回整帧时冻结几何：帧还在路上也不许露出背景色`() {
        val vp = viewport().zoom(2.0)
        val asked = vp.visibleRect(box.first, box.second)
        // 被控端口前发的就是这一块（裁剪态的样子）。
        vp.offerFrame(asked, 1920, 1080)
        vp.commitOfferedFrame()
        assertTrue("裁剪态本身没有空洞（帧就是可视区那一块）", vp.holeFree())

        // 用户开始拖（= 切回整帧）：整帧还在一个往返之外，此时冻结几何。
        vp.freezePanUntilCovered()
        assertTrue(vp.isPanFrozen)
        val before = vp.fit(box.first, box.second)
        assertFalse("冻结期间平移不许生效", vp.applyPan(box.first, box.second, 240.0, 0.0))
        assertFalse("冻结期间缩放同样不许生效", vp.applyPinch(box.first, box.second, 630.0, 1100.0, 1.2))
        assertEquals("冻结期间画面一个像素都不许动", before, vp.fit(box.first, box.second))
        assertTrue("冻结期间不许出现空洞", vp.holeFree())

        // 整帧到了：几何放开，用户的手势从这一刻起生效。
        vp.offerFrame(SourceRect.FULL, 1920, 1080)
        vp.commitOfferedFrame()
        assertFalse("整帧上屏后必须解冻", vp.isPanFrozen)
        assertTrue(vp.applyPan(box.first, box.second, 240.0, 0.0))
        assertTrue("整帧上屏后平移依然没有空洞", vp.holeFree())
    }

    @Test
    fun `不冻结的话同一段拖动会露出背景色（这条判据的坏输入）`() {
        val vp = viewport().zoom(2.0)
        val asked = vp.visibleRect(box.first, box.second)
        vp.offerFrame(asked, 1920, 1080)
        vp.commitOfferedFrame()
        // 故意不冻结：模拟改之前的裁剪态。
        assertTrue(vp.applyPan(box.first, box.second, 240.0, 0.0))
        assertFalse("没有整帧还在平移：视口里已经出现没有任何像素的区域", vp.holeFree())
    }
}
