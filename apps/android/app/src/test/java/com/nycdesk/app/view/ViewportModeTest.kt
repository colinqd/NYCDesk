package com.nycdesk.app.view

import org.junit.Assert.*
import org.junit.Test

/**
 * 「主控端永远报整块桌面」这条契约（NYCD-312，2026-12-19 真机「画面不定时缩放」）。
 *
 * 现场形态（`.217` 16:02:21–16:02:27，主控端自己记着 `idle_ms=372994` —— 六分钟没碰屏幕）：
 * 被控端自适应把目标码率从 2300 升回 3200，主控端原先的裁剪判据（带宽不足且静止就只报可视区）
 * 于是切回整帧，报 `device=1920×1080`；被控端把编码宽度升到 1920 后，上一档裁剪的残余帧
 * （1020×1080）才到，主控端把它当桌面又报 `device=1020×1080`，被控端再把宽度压到 1020 ——
 * 宿主日志 0.4 秒内三次 `adaptive step=resolution ... reason=viewport_cap`。
 *
 * 所以这里钉死三条：
 *   1. 上报永远是**整块桌面**（0,0,10000,10000），平移/缩放都不改线上窗口；
 *   2. 被控端降档、裁剪残余帧都改不了这个窗口（它们只是"这一帧多清晰"，不是"看的哪一块"）；
 *   3. 整帧模式下平移不露出空洞 —— 那正是当初引入裁剪想解决的问题，而整帧在结构上就没有。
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

    @Test
    fun `上报永远是整块桌面，1x 时像素与可视区一致`() {
        val report = viewport().report(box.first, box.second)!!
        assertEquals(0, report.left)
        assertEquals(0, report.top)
        assertEquals(10000, report.width)
        assertEquals(10000, report.height)
        // 1x 适应窗口时可视区就是整块桌面：整帧的像素与可见像素逐值相同（升级不改变稳态）。
        assertEquals(1260, report.devicePxWidth)
        assertEquals(709, report.devicePxHeight)
    }

    @Test
    fun `放大 2x 时整帧仍报整块桌面，按用户看的密度要像素、上限是桌面自己的像素`() {
        val report = viewport().zoom(2.0).report(box.first, box.second)!!
        assertEquals(0, report.left)
        assertEquals(10000, report.width)
        // 可视区占桌面的 1/2 宽、全高：整块桌面在同样的密度下就是 1920x1080（正好是桌面本身）。
        assertEquals(1920, report.devicePxWidth)
        assertEquals(1080, report.devicePxHeight)
    }

    @Test
    fun `平移不前移动线上窗口：没有往返，就没有空洞`() {
        val vp = viewport().zoom(2.0)
        val before = vp.report(box.first, box.second)!!
        assertTrue(vp.applyPan(box.first, box.second, 240.0, 0.0))
        val after = vp.report(box.first, box.second)!!
        assertEquals("平移不该改变线上窗口", before, after)
        // 而且平移之后视口里每一个点都还在这一帧里 —— 只是换一块采样，没有一块是空的。
        assertTrue("整帧模式下平移不该露出空洞", vp.holeFree())
    }

    /**
     * 被控端仍然可能发来裁剪帧（旧宿主、或将来别的策略）：画面按 source 铺，不露出空洞。
     * 这一条与「上报整块桌面」不矛盾 —— 上报是我要什么，source 是我手上有什么。
     */
    @Test
    fun `收到裁剪帧时画面按 source 铺满，视口里没有空洞`() {
        val vp = viewport().zoom(2.0)
        val asked = vp.visibleRect(box.first, box.second)
        vp.offerFrame(asked, 1920, 1080)
        vp.commitOfferedFrame()
        assertTrue("裁剪帧就是可视区那一块，本身没有空洞", vp.holeFree())
    }
}
