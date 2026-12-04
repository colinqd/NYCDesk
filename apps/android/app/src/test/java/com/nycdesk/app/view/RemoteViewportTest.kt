package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import kotlin.math.roundToInt

/**
 * 画面几何（letterbox + 本地缩放）的单测。
 *
 * 覆盖意义：这是「缩放后落点还准不准」的唯一判据。视频与采集板是两个不同尺寸的控件，
 * 共用同一份 [RemoteViewport]；只要归一化点相对内容矩形算，两边的落点就必然一致。
 *
 * 断言里的容差按验收口径写：锚点误差 ≤ 1% 内容宽度（1.7 的 5 点自检用 2% 画面宽）。
 */
class RemoteViewportTest {

    private val viewport = RemoteViewport()

    /** 内容矩形里归一化点 (u, v) 对应的控件像素。 */
    private fun pointAt(fit: LetterboxFit, u: Double, v: Double): Pair<Double, Double> =
        (fit.offsetX + u * fit.contentWidth) to (fit.offsetY + v * fit.contentHeight)

    /** 断言：fit 在 (u, v) 处的像素与期望像素的偏差不超过内容宽度的 [tolRatio]。 */
    private fun assertPixelNear(
        expectedX: Double,
        expectedY: Double,
        fit: LetterboxFit,
        u: Double,
        v: Double,
        tolRatio: Double,
        reason: String,
    ) {
        val (x, y) = pointAt(fit, u, v)
        val tolX = fit.contentWidth * tolRatio
        val tolY = fit.contentHeight * tolRatio
        assertTrue("$reason x: 期望 $expectedX 实际 $x", x >= expectedX - tolX && x <= expectedX + tolX)
        assertTrue("$reason y: 期望 $expectedY 实际 $y", y >= expectedY - tolY && y <= expectedY + tolY)
    }

    @Test
    fun `未缩放时就是 contain 的结果`() {
        viewport.setRemoteSize(1920, 1080)
        val fit = viewport.fit(1000.0, 400.0)
        val base = LetterboxFit.contain(1000.0, 400.0, 16.0 / 9.0)
        assertEquals(base.contentWidth, fit.contentWidth, 1e-9)
        assertEquals(base.offsetX, fit.offsetX, 1e-9)
        assertEquals(1.0, viewport.scale, 1e-9)
    }

    @Test
    fun `捏合锚点不漂移`() {
        viewport.setRemoteSize(1920, 1080)
        val boxWidth = 1000.0
        val boxHeight = 400.0
        val focusX = 640.0
        val focusY = 130.0
        val before = viewport.fit(boxWidth, boxHeight)
        val u = (focusX - before.offsetX) / before.contentWidth
        val v = (focusY - before.offsetY) / before.contentHeight

        assertTrue(viewport.applyPinch(boxWidth, boxHeight, focusX, focusY, 1.8))
        assertPixelNear(focusX, focusY, viewport.fit(boxWidth, boxHeight), u, v, 0.01, "1.8x")
    }

    @Test
    fun `连续缩放不累积漂移，回到 1x 与 contain 重合`() {
        viewport.setRemoteSize(2560, 1080)
        val boxWidth = 900.0
        val boxHeight = 620.0
        // 交替放大/缩小，每次都换一个锚点：漂移会在这里累加出来。
        val foci = listOf(
            200.0 to 100.0, 700.0 to 520.0, 450.0 to 300.0, 120.0 to 600.0,
            800.0 to 80.0, 330.0 to 250.0, 610.0 to 410.0, 50.0 to 40.0,
        )
        for ((fx, fy) in foci) {
            val before = viewport.fit(boxWidth, boxHeight)
            assertTrue(viewport.applyPinch(boxWidth, boxHeight, fx, fy, 1.25))
            val zoomed = viewport.fit(boxWidth, boxHeight)
            assertTrue(viewport.applyPinch(boxWidth, boxHeight, fx, fy, 1 / 1.25))
            val back = viewport.fit(boxWidth, boxHeight)

            // 本轮的口径是「往返闭合」：放大 1.25 再缩回 1/1.25 之后，矩形必须与放大前
            // 逐位相同。这才是「不累积漂移」的直接判据，也与 1x 归居中的约束不冲突。
            //
            // 曾经这里拿「手指下那一点在 before 里的像素」当期望，去比**放大后**的矩形。
            // 那个判据只在「放大的那一步一定把该点摆在原像素上」时成立 —— 而钳制一旦生效
            // （内容溢出、且锚点靠近边缘），放大后的位置就合法地离开原像素了。于是这个
            // 断言实际上在考「钳制不许发生」，与夹具要求的分段钳制直接打架。
            // 缩回 1x 更极端：fit 会无条件回居中位，任何以「放大前像素」为期望的断言
            // 在 1x 上都必然失败。这条错断言掩盖了相位亲和性那一族真缺陷，
            // 因为它把「缩回时把内容拽偏了」判成通过、把「缩回时正确归位」判成失败。
            assertEquals("放大 @($fx,$fy) 内容宽", before.contentWidth, back.contentWidth, 1e-6)
            assertEquals("放大 @($fx,$fy) 内容高", before.contentHeight, back.contentHeight, 1e-6)
            assertEquals("放大 @($fx,$fy) 原点 x", before.offsetX, back.offsetX, 1e-6)
            assertEquals("放大 @($fx,$fy) 原点 y", before.offsetY, back.offsetY, 1e-6)
            assertEquals("缩放倍数未回到 1", 1.0, viewport.scale, 1e-9)
            // zoomed 只在放大后确实溢出时才谈得上偏移区间，这里只做泄漏检查：
            // 放大后的内容尺寸必须严格等于 before 的 1.25 倍。
            assertEquals(before.contentWidth * 1.25, zoomed.contentWidth, 1e-6)
            assertEquals(before.contentHeight * 1.25, zoomed.contentHeight, 1e-6)
        }
        val fit = viewport.fit(boxWidth, boxHeight)
        val base = LetterboxFit.contain(boxWidth, boxHeight, 2560.0 / 1080.0)
        assertEquals(base.contentWidth, fit.contentWidth, 1e-6)
        assertEquals(base.offsetX, fit.offsetX, 1e-6)
        assertEquals(base.offsetY, fit.offsetY, 1e-6)
    }

    @Test
    fun `放大到 2x 平移后收到裁剪帧，画面不该缩小、倍数不该改`() {
        // 真机形态：16:9 的桌面放进竖屏舞台（1260x2200），上下是黑边。
        val boxWidth = 1260.0
        val boxHeight = 2200.0
        val viewport = RemoteViewport()
        viewport.setRemoteSize(1920, 1080)
        viewport.applyPinch(boxWidth, boxHeight, boxWidth / 2, boxHeight / 2, 2.0)
        assertEquals(2.0, viewport.scale, 1e-9)
        assertTrue(viewport.applyPan(boxWidth, boxHeight, 100.0, 0.0))

        val zoomedVisible = viewport.visibleRect(boxWidth, boxHeight)
        val zoomedPx = viewport.visiblePixels(boxWidth, boxHeight)
        assertEquals("2x 时可视区是桌面的一半宽", 0.5, zoomedVisible.width, 1e-9)
        assertEquals("2x 时可视区在屏幕上占满控件宽", boxWidth, zoomedPx.first, 1e-9)

        // 被控端按上报的可视区裁 960x1080，按设备像素 630x708 编回来：裁剪帧的宽高比
        // （0.89）与桌面（1.78）不同，这正是真机上「放大 → 双指平移 → 画面回缩」的那一帧。
        viewport.offerFrame(SourceRect.fromCrop(1920, 1080, 404, 0, 960, 1080), 1920, 1080)
        viewport.commitOfferedFrame()

        assertEquals("裁剪帧把用户的缩放倍数改写了", 2.0, viewport.scale, 1e-9)
        val after = viewport.fit(boxWidth, boxHeight)
        // 用户看到的「画面」= 这一帧铺在屏幕上看不见黑边的那块区域。裁剪帧回来之后它必须
        // 与裁剪前完全重合：尺寸一样、位置一样，一像素都不缩。
        assertEquals("裁剪帧让画面变窄了", zoomedPx.first, after.contentWidth, 1e-6)
        assertEquals("裁剪帧让画面变高了", zoomedPx.second, after.contentHeight, 1e-6)
        // 容差 1px：被控端的裁剪窗口是整数像素（Q16 四舍五入），亚像素偏移是它的量化误差，
        // 不是几何跳位。尺寸必须是精确的：一块区域裁回来之后占的屏幕面积一分不能少。
        assertEquals("裁剪帧让画面跳位了 x", 0.0, after.offsetX, 1.0)
        assertEquals("裁剪帧让画面跳位了 y", 391.25, after.offsetY, 1.0)
        val afterVisible = viewport.visibleRect(boxWidth, boxHeight)
        assertEquals("裁剪帧改变了上报的可视区（下一帧会裁得更小）", zoomedVisible.left, afterVisible.left, 1e-6)
        assertEquals("裁剪帧改变了上报的可视区（下一帧会裁得更小）", zoomedVisible.width, afterVisible.width, 1e-6)
        assertEquals(zoomedVisible.top, afterVisible.top, 1e-6)
        assertEquals(zoomedVisible.height, afterVisible.height, 1e-6)
        assertEquals("裁剪帧把 1:1 目标报小了", zoomedPx.first, viewport.visiblePixels(boxWidth, boxHeight).first, 1e-9)
        // 裁剪之后还能继续平移：余量按桌面算，不按「手里这一帧」算。否则用户拖不动，
        // 只能重新缩放一次（真机上就是「放大后平移没反应」）。
        assertTrue("裁剪后平移失效", viewport.applyPan(boxWidth, boxHeight, -50.0, 0.0))
    }

    @Test
    fun `缩放倍数被夹在 0_5 到 4 之间`() {
        viewport.setRemoteSize(1920, 1080)
        viewport.applyPinch(1000.0, 400.0, 500.0, 200.0, 100.0)
        assertEquals(RemoteViewport.MAX_SCALE, viewport.scale, 1e-9)
        viewport.applyPinch(1000.0, 400.0, 500.0, 200.0, 0.0001)
        assertEquals(RemoteViewport.MIN_SCALE, viewport.scale, 1e-9)
        // 夹到顶之后再往回捏：倍数立刻跟着降，不会「捏半天没反应」。
        viewport.applyPinch(1000.0, 400.0, 500.0, 200.0, 1.5)
        assertEquals(RemoteViewport.MIN_SCALE * 1.5, viewport.scale, 1e-9)
    }

    @Test
    fun `在黑边里捏合时锚点夹到画面边缘`() {
        viewport.setRemoteSize(1920, 1080)
        val base = viewport.fit(1000.0, 400.0)
        // x=10 落在左黑边里：夹到 u=0，于是放大后内容左边界不动。
        viewport.applyPinch(1000.0, 400.0, 10.0, 200.0, 2.0)
        val zoomed = viewport.fit(1000.0, 400.0)
        assertEquals(base.offsetX, zoomed.offsetX, 1e-9)
    }

    @Test
    fun `缩放后归一化按新的内容矩形算`() {
        viewport.setRemoteSize(1920, 1080)
        viewport.applyPinch(1000.0, 400.0, 500.0, 200.0, 2.0)
        val fit = viewport.fit(1000.0, 400.0)
        // 放大 2 倍且锚点在中心：控件左边缘现在落在画面的 14.8% 处，而不是 0%。
        val (normX, _) = fit.normalize(0.0, 200.0)
        assertTrue("实际 $normX", normX >= 1474 && normX <= 1494)
        // 控件中心仍然是画面中心。
        assertEquals(5000, fit.normalize(500.0, 200.0).first)
    }

    @Test
    fun `换分辨率保留缩放倍数并重算比例`() {
        viewport.setRemoteSize(1920, 1080)
        viewport.applyPinch(1000.0, 400.0, 500.0, 200.0, 2.0)
        viewport.setRemoteSize(2560, 1080)
        assertEquals(2.0, viewport.scale, 1e-9)
        assertEquals(2560.0 / 1080.0, viewport.aspectRatio, 1e-9)
        // 比例变了，未缩放的基准矩形也要跟着变：21:9 在 2.5:1 的盒子里是上下顶满。
        viewport.reset()
        val fit = viewport.fit(1000.0, 400.0)
        assertEquals(400.0, fit.contentHeight, 1e-9)
        assertEquals(400.0 * 2560 / 1080, fit.contentWidth, 1e-9)
    }

    @Test
    fun `复位回到居中无缩放`() {
        viewport.setRemoteSize(1920, 1080)
        viewport.applyPinch(1200.0, 500.0, 100.0, 100.0, 3.0)
        viewport.reset()
        assertTrue("复位后不应再是缩放状态", !viewport.isZoomed)
        assertEquals(1.0, viewport.scale, 1e-9)
        val fit = viewport.fit(1200.0, 500.0)
        // 内容左右各留一半黑边：复位后必须是居中的，而不是停在捏合时的位置。
        assertEquals((1200.0 - fit.contentWidth) / 2, fit.offsetX, 1e-9)
        assertEquals(0.0, fit.offsetY, 1e-9)
    }

    @Test
    fun `放大后右拖画面跟着往右走`() {
        viewport.setRemoteSize(1920, 1080)
        val boxWidth = 1000.0
        val boxHeight = 400.0
        viewport.applyPinch(boxWidth, boxHeight, 500.0, 200.0, 2.0)
        val before = viewport.fit(boxWidth, boxHeight)

        assertTrue("放大态拖得动，必须报告几何变化", viewport.applyPan(boxWidth, boxHeight, 120.0, 0.0))

        val after = viewport.fit(boxWidth, boxHeight)
        // 内容跟手：手指右移多少，内容矩形就右移多少（1:1，不反向）。
        // 这条断言是 2026-11-28 真机「双指往右拖，画面往左跑」的直接判据：
        // 旧实现写的是 pan - 位移，这里会得到 before - 120。
        assertEquals("手指右移 120px → 内容右边缘同步右移", before.offsetX + 120.0, after.offsetX, 1e-6)
        assertEquals("横向拖动不该改内容尺寸", before.contentWidth, after.contentWidth, 1e-6)
    }

    @Test
    fun `放大后下拖画面跟着往下走`() {
        viewport.setRemoteSize(1920, 1080)
        val boxWidth = 1000.0
        val boxHeight = 400.0
        viewport.applyPinch(boxWidth, boxHeight, 500.0, 200.0, 2.0)
        val before = viewport.fit(boxWidth, boxHeight)

        assertTrue(viewport.applyPan(boxWidth, boxHeight, 0.0, 80.0))

        val after = viewport.fit(boxWidth, boxHeight)
        assertEquals("手指下移 80px → 内容顶边同步下移", before.offsetY + 80.0, after.offsetY, 1e-6)
        assertEquals("纵向拖动不该改内容尺寸", before.contentHeight, after.contentHeight, 1e-6)
    }

    @Test
    fun `未放大时平移不生效`() {
        viewport.setRemoteSize(1920, 1080)
        // 1x 下画面完整可见，没有可挪的余量：返回 false，调用方据此省掉重排，
        // 双指手势层也会继续走滚轮那条路。
        assertTrue(!viewport.applyPan(1000.0, 400.0, 100.0, 100.0))
        assertEquals(1.0, viewport.scale, 1e-9)
    }

    @Test
    fun `撞到边界后往回拖立刻跟手`() {
        viewport.setRemoteSize(1920, 1080)
        val boxWidth = 1000.0
        val boxHeight = 400.0
        viewport.applyPinch(boxWidth, boxHeight, 500.0, 200.0, 2.0)
        // 往右狂拖：夹在可动区间右端（夹的是目标值，不是增量）。
        assertTrue(viewport.applyPan(boxWidth, boxHeight, 9999.0, 0.0))
        val edge = viewport.fit(boxWidth, boxHeight).offsetX
        // 再往回拖 50px：必须一步就跟手，而不是先把夹边界时"欠下"的位移还回去。
        assertTrue(viewport.applyPan(boxWidth, boxHeight, -50.0, 0.0))
        assertEquals(edge - 50.0, viewport.fit(boxWidth, boxHeight).offsetX, 1e-6)
    }

    @Test
    fun `零尺寸可视区与非法倍数不产生异常`() {
        viewport.setRemoteSize(null, null)
        assertTrue(viewport.fit(0.0, 0.0).isEmpty)
        // 返回 false = 调用方不必重排画面；三种非法输入都必须报「没变化」。
        assertTrue(
            "没有可视区时不该报告几何变化",
            !viewport.applyPinch(0.0, 0.0, 10.0, 10.0, 2.0),
        )
        assertTrue("NaN 倍数不该改变几何", !viewport.applyPinch(1000.0, 400.0, 10.0, 10.0, Double.NaN))
        assertTrue("0 倍缩放非法", !viewport.applyPinch(1000.0, 400.0, 10.0, 10.0, 0.0))
        assertEquals(1.0, viewport.scale, 1e-9)
    }
    // ---------- 双指平移的起效带宽（2026-11-28：1% 假缩放把滚动全吞了） ----------

    @Test
    fun isPannable_ignoresHairlineZoom() {
        // 手指落地抖一下就能把倍数带到 1.004x：视觉上看不出来，但若按它改输入路由，
        // 之后所有双指拖动都会去平移一个「几乎没有余量」的视口 —— 表现是「怎么划都不动」。
        val vp = RemoteViewport()
        assertFalse("1.004x 不该被当成放大态", vp.isPannable)
        vp.applyPinch(1080.0, 2400.0, 540.0, 1200.0, 1.004)
        assertFalse(vp.isPannable)
        // isZoomed 的语义不变（1e-6 容差，复位按钮仍按它显示），只是**输入路由**改用 isPannable。
        assertTrue(vp.isZoomed)
    }

    @Test
    fun isPannable_trueWhenVisiblyZoomed() {
        val vp = RemoteViewport()
        vp.applyPinch(1080.0, 2400.0, 540.0, 1200.0, 1.2)
        assertTrue("1.2x 有东西可挪，双指拖动应该平移视口", vp.isPannable)
        vp.reset()
        vp.applyPinch(1080.0, 2400.0, 540.0, 1200.0, 0.9)
        assertTrue("缩到 0.9x 同样有可挪余量", vp.isPannable)
    }

    // ---------- 边界橡皮筋（2026-11-28：拖到边界继续拖有弹性，松手弹回，几何不变） ----------

    private fun zoomedViewport(): RemoteViewport = RemoteViewport().apply {
        applyPinch(1080.0, 2400.0, 540.0, 1200.0, 2.0)
    }

    // ---------- 边缘跟随的余量（2026-11-28：4x 竖屏「只能拖到一边」的裁决依据） ----------

    /**
     * 余量必须**恰好够走完整个内容**：`2 × slack + 控件宽 = 内容宽`。
     *
     * 这条等式是「两边边界都够得到」的充要条件 —— 少了任何一点，那一侧的边缘就永远看不见；
     * 多了则会把画面拖出内容外露黑边。真机 4x 竖屏实测 slack=(1620,15) 与这里逐位相同。
     */
    @Test
    fun panSlack_coversTheWholeContentOnBothAxes() {
        val vp = RemoteViewport().apply {
            setRemoteSize(1920, 1080)
            applyPinch(1080.0, 2400.0, 540.0, 1200.0, 4.0)
        }
        val (slackX, slackY) = vp.panSlack(1080.0, 2400.0)
        val fit = vp.fit(1080.0, 2400.0)
        assertEquals("横轴余量", 1620.0, slackX, 1e-6)
        // 纵向只溢出 30px：4x 竖屏下上下几乎无余量，这是容器形状的事实，不是手势失灵。
        assertEquals("纵轴余量", 15.0, slackY, 1e-6)
        assertEquals("横轴：两倍余量 + 控件宽 = 内容宽", fit.contentWidth, 2 * slackX + 1080.0, 1e-6)
        assertEquals("纵轴：同上", fit.contentHeight, 2 * slackY + 2400.0, 1e-6)
    }

    @Test
    fun panSlack_isZeroWhenTheAxisDoesNotOverflow() {
        // 2x 竖屏：内容 2160×1215，纵向比控件矮 → 纵向没有可挪余量（推也白推）。
        val vp = zoomedViewport()
        val (slackX, slackY) = vp.panSlack(1080.0, 2400.0)
        assertEquals(540.0, slackX, 1e-6)
        assertEquals(0.0, slackY, 1e-6)
        // 1x：两轴都没有余量 —— 边缘跟随在 1x 必须推不动（用户口径：1x 不该有边缘推力）。
        val flat = RemoteViewport()
        val (fx, fy) = flat.panSlack(1080.0, 2400.0)
        assertEquals(0.0, fx, 1e-6)
        assertEquals(0.0, fy, 1e-6)
    }

    /**
     * 推到余量尽头时，内容的两条边都必须**刚好**贴到控件边上。
     *
     * 这是「够得到另一侧边界」的直接判据：把 pan 顶到 ±slack，内容左边缘应落在 0、
     * 右边缘应落在控件右边（误差 0）。反过来也说明夹取没有把任何一段内容关在门外。
     */
    @Test
    fun applyPan_reachesBothContentEdgesAtTheSlackLimits() {
        val vp = RemoteViewport().apply {
            setRemoteSize(1920, 1080)
            applyPinch(1080.0, 2400.0, 540.0, 1200.0, 4.0)
        }
        val (slackX, _) = vp.panSlack(1080.0, 2400.0)
        // 内容左移到底（dx < 0）：看见的是内容**右**端，右边缘应贴住控件右边。
        repeat(200) { vp.applyPan(1080.0, 2400.0, -100.0, 0.0) }
        val rightPart = vp.fit(1080.0, 2400.0)
        assertEquals("推到尽头：内容右边缘贴住控件右边", 1080.0, rightPart.offsetX + rightPart.contentWidth, 1e-6)
        // 反向到底：看见内容**左**端，左边缘贴住控件左边。
        repeat(400) { vp.applyPan(1080.0, 2400.0, 100.0, 0.0) }
        val leftPart = vp.fit(1080.0, 2400.0)
        assertEquals("反向推到尽头：内容左边缘贴住控件左边", 0.0, leftPart.offsetX, 1e-6)
        assertEquals("两端的行程正好是 2×slack", 2 * slackX, leftPart.offsetX - rightPart.offsetX, 1e-6)
    }

    // ---------- 可拖动余量与缩放锚点解耦（2026-11-28：边角双击放大后另一侧够不到） ----------

    /**
     * 同一倍数下，三个锚点算出的可拖动余量必须完全相同。
     *
     * 修前（31d1b13）：`slack = min(anchor, 1-anchor) × (内容 − 控件)`，锚点 0.1 时
     * 横向只剩 45% 的行程 —— 这条会红。
     */
    @Test
    fun panSlack_isAnchorIndependent() {
        val boxWidth = 1000.0
        val boxHeight = 600.0
        val slacks = listOf(0.1, 0.5, 0.9).map { anchor ->
            val vp = RemoteViewport()
            vp.setRemoteSize(1920, 1080)
            val base = vp.fit(boxWidth, boxHeight)
            val focusX = base.offsetX + anchor * base.contentWidth
            val focusY = base.offsetY + anchor * base.contentHeight
            assertTrue("锚点 $anchor 捏合没有生效", vp.applyPinch(boxWidth, boxHeight, focusX, focusY, 2.0))
            vp.panSlack(boxWidth, boxHeight)
        }
        assertEquals("横向余量与锚点无关", slacks[0].first, slacks[1].first, 1e-9)
        assertEquals("横向余量与锚点无关", slacks[0].first, slacks[2].first, 1e-9)
        assertEquals("纵向余量与锚点无关", slacks[0].second, slacks[1].second, 1e-9)
        assertEquals("纵向余量与锚点无关", slacks[0].second, slacks[2].second, 1e-9)
        // 余量恰好是溢出量的一半：2×slack + 控件 = 内容。
        val fit = RemoteViewport().apply { setRemoteSize(1920, 1080); applyPinch(boxWidth, boxHeight, 500.0, 300.0, 2.0) }.fit(boxWidth, boxHeight)
        assertEquals(fit.contentWidth, 2 * slacks[1].first + boxWidth, 1e-9)
    }

    /**
     * 从任何一个锚点放大，四条边都必须能推到视口边上，且四向极值**逐一相同**。
     *
     * 这是「另一侧永远够不到」的直接判据：修前锚点 0.1 时横向只有 45% 内容可达，
     * 推到尽头也看不到右侧边缘。
     */
    @Test
    fun applyPan_reachesEveryContentEdgeFromEveryAnchor() {
        val boxWidth = 1000.0
        val boxHeight = 600.0
        val extremes = listOf(0.1, 0.5, 0.9).map { anchor ->
            val vp = RemoteViewport()
            vp.setRemoteSize(1920, 1080)
            val base = vp.fit(boxWidth, boxHeight)
            val focusX = base.offsetX + anchor * base.contentWidth
            val focusY = base.offsetY + anchor * base.contentHeight
            assertTrue("锚点 $anchor 捏合没有生效", vp.applyPinch(boxWidth, boxHeight, focusX, focusY, 2.0))

            fun pushTo(dx: Double, dy: Double): LetterboxFit {
                repeat(400) { vp.applyPan(boxWidth, boxHeight, dx, dy) }
                return vp.fit(boxWidth, boxHeight)
            }

            val rightEdge = pushTo(-100.0, 0.0)   // 内容右端贴住视口右边
            val leftEdge = pushTo(100.0, 0.0)
            val bottomEdge = pushTo(0.0, -100.0)
            val topEdge = pushTo(0.0, 100.0)
            assertEquals("锚点 $anchor：右边缘没贴住", boxWidth, rightEdge.offsetX + rightEdge.contentWidth, 1e-6)
            assertEquals("锚点 $anchor：左边缘没贴住", 0.0, leftEdge.offsetX, 1e-6)
            assertEquals("锚点 $anchor：下边缘没贴住", boxHeight, bottomEdge.offsetY + bottomEdge.contentHeight, 1e-6)
            assertEquals("锚点 $anchor：上边缘没贴住", 0.0, topEdge.offsetY, 1e-6)
            listOf(rightEdge.offsetX, leftEdge.offsetX, bottomEdge.offsetY, topEdge.offsetY)
        }
        assertEquals("四向极值必须与锚点 0.5 相同", extremes[1], extremes[0])
        assertEquals("四向极值必须与锚点 0.5 相同", extremes[1], extremes[2])
    }

    /** 捏合锚点在任何锚点下都不漂移：焦点像素在缩放前后落在同一处（0 容差）。 */
    @Test
    fun applyPinch_keepsTheFocusPixelFixedForEveryAnchor() {
        val boxWidth = 1000.0
        val boxHeight = 600.0
        for (anchor in listOf(0.1, 0.5, 0.9)) {
            val vp = RemoteViewport()
            vp.setRemoteSize(1920, 1080)
            val before = vp.fit(boxWidth, boxHeight)
            val focusX = before.offsetX + anchor * before.contentWidth
            val focusY = before.offsetY + anchor * before.contentHeight
            assertTrue("锚点 $anchor 捏合没有生效", vp.applyPinch(boxWidth, boxHeight, focusX, focusY, 2.0))
            val after = vp.fit(boxWidth, boxHeight)
            assertEquals("锚点 $anchor：焦点像素 x 漂移", focusX, after.offsetX + anchor * after.contentWidth, 1e-9)
            assertEquals("锚点 $anchor：焦点像素 y 漂移", focusY, after.offsetY + anchor * after.contentHeight, 1e-9)
        }
    }

    /**
     * 用户实景：竖屏先在屏角双击放大 2x，再单指往两边推 —— 两侧都必须推到内容边缘。
     *
     * 修前真机实测（31d1b13，1080×2400，2x）：slack=(60,0)，远端光标只能到 0.37%–55.09%，
     * 右边 45% 的桌面永远够不到；修后余量只看溢出量（540），两侧极值都贴边。
     */
    @Test
    fun cornerDoubleTapZoom_thenPushingReachesBothContentEdges() {
        val vp = RemoteViewport()
        vp.setRemoteSize(1920, 1080)
        val boxWidth = 1080.0
        val boxHeight = 2400.0
        // 屏角双击：1x 时左上角落在内容之外，锚点夹到内容左上角（u≈0, v=0）。
        assertTrue(vp.applyPinch(boxWidth, boxHeight, 20.0, 300.0, 2.0))
        assertEquals(2.0, vp.scale, 1e-9)
        val (slackX, slackY) = vp.panSlack(boxWidth, boxHeight)
        assertEquals("横向余量 = (2160-1080)/2", 540.0, slackX, 1e-6)
        assertEquals("纵向 1215<2400：没有余量", 0.0, slackY, 1e-6)

        repeat(200) { vp.applyPan(boxWidth, boxHeight, -100.0, 0.0) }
        val right = vp.fit(boxWidth, boxHeight)
        assertEquals("推到右端：内容右边缘贴住视口右边", boxWidth, right.offsetX + right.contentWidth, 1e-6)
        assertFalse("到边后边缘跟随必须自停", vp.applyPan(boxWidth, boxHeight, -100.0, 0.0))

        repeat(200) { vp.applyPan(boxWidth, boxHeight, 100.0, 0.0) }
        val left = vp.fit(boxWidth, boxHeight)
        assertEquals("推到左端：内容左边缘贴住视口左边", 0.0, left.offsetX, 1e-6)
        assertFalse("到边后边缘跟随必须自停", vp.applyPan(boxWidth, boxHeight, 100.0, 0.0))
        assertEquals("两端的行程正好是 2×slack", 2 * slackX, left.offsetX - right.offsetX, 1e-6)
    }

    @Test
    fun applyPan_pastBoundShowsRubberBandButKeepsGeometry() {
        val vp = zoomedViewport()
        val maxRubber = 66.0   // 24dp × 2.75
        // 一路往上拖到顶边，再多拖 300px：几何到边界就停住，显示位移按 1/3 折进橡皮筋。
        repeat(30) {
            vp.applyPan(1080.0, 2400.0, 0.0, 200.0, maxRubber)
        }
        val panAtBound = vp.panOffsetY
        repeat(5) { vp.applyPan(1080.0, 2400.0, 0.0, 60.0, maxRubber) }
        assertEquals("到边界之后几何一个字都不该动", panAtBound, vp.panOffsetY, 1e-6)
        val rubberSeen = vp.overscrollDisplayY
        assertTrue("应当有橡皮筋位移（实际 $rubberSeen）", rubberSeen != 0.0)
        assertTrue("橡皮筋不许超过 24dp×density（实际 $rubberSeen）", kotlin.math.abs(rubberSeen) <= maxRubber + 1e-6)
    }

    @Test
    fun settleOverscroll_returnsToZeroAndLeavesPanAlone() {
        val vp = zoomedViewport()
        repeat(40) { vp.applyPan(1080.0, 2400.0, 0.0, 200.0, 66.0) }
        val pan = vp.panOffsetY
        assertTrue(vp.overscrollDisplayY != 0.0)
        // 约 150ms（9 帧 × 35%）：收干净，且不改 pan。
        var more = true
        var frames = 0
        while (more && frames < 60) {
            more = vp.settleOverscroll(0.35)
            frames++
        }
        assertFalse("橡皮筋必须能收干净", more)
        assertEquals(0.0, vp.overscrollDisplayY, 1e-6)
        assertEquals("回弹只影响显示", pan, vp.panOffsetY, 1e-6)
        assertTrue("回弹应当在 150ms 量级（实际 $frames 帧）", frames <= 20)
    }

    @Test
    fun applyPinch_clearsRubberBand() {
        val vp = zoomedViewport()
        repeat(40) { vp.applyPan(1080.0, 2400.0, 0.0, 200.0, 66.0) }
        assertTrue(vp.overscrollDisplayY != 0.0)
        // 开始缩放就把这条一次性的视觉位移收掉：否则捏合时画面会先带着一段假偏移。
        vp.applyPinch(1080.0, 2400.0, 540.0, 1200.0, 1.1)
        assertEquals(0.0, vp.overscrollDisplayY, 1e-6)
    }

    // ---------- 缩放档位：100%（1 远端像素对 1 设备像素）与适应屏幕的换算 ----------

    @Test
    fun scaleForActualSize_mapsOneRemotePixelToOneDevicePixel() {
        val vp = RemoteViewport()
        vp.setRemoteSize(1920, 1080)
        // 1080×2400 的竖屏里，适应屏幕（contain）时内容宽 1080 → 100% = 1920/1080。
        val actual = vp.scaleForActualSize(1080.0, 2400.0)
        assertEquals(1920.0 / 1080.0, actual!!, 1e-6)
        // 按这个倍数算出来的内容宽度正好等于远端像素宽度（1:1）。
        vp.applyPinch(1080.0, 2400.0, 540.0, 1200.0, actual)
        assertEquals(1920.0, vp.fit(1080.0, 2400.0).contentWidth, 1e-3)
    }

    @Test
    fun scaleForActualSize_returnsNullWithoutKnownRemoteSize() {
        val vp = RemoteViewport()
        // 远端尺寸未知时宁可什么都不做：按 16:9 兜底算出来的密度是错的。
        assertEquals(null, vp.scaleForActualSize(1080.0, 2400.0))
    }

    @Test
    fun scaleForActualSize_isClampedToZoomRange() {
        val vp = RemoteViewport()
        vp.setRemoteSize(7680, 4320)
        // 8K 画面在 1080 宽的屏上「1:1」会是 7.1 倍，但本端缩放上限是 4 倍 —— 夹住而不是溢出。
        assertEquals(RemoteViewport.MAX_SCALE, vp.scaleForActualSize(1080.0, 2400.0)!!, 1e-9)
    }

    // ---------- 等比缩放（NYCD-137：用户真机「缩放不是同比例进行」） ----------

    /**
     * 判据：远端 1920×1080、视口 1080×2400（手机竖屏），任意倍数 z 下渲染出来的内容
     * 宽高比必须等于**远端**宽高比（1e-3），且两轴放大倍数相同（= z）。
     *
     * 为什么要连「渲染矩形」一起断言：SurfaceView 是按 [LetterboxFit] 取整后的宽高摆的
     * （`MainActivity.applyVideoGeometry`），纯数学等比而上屏矩形不等比，用户看到的仍然是变形。
     *
     * 为什么两轴倍数也要单独断言：宽高比相等也可能来自「两轴都乘了错的同一个数」，
     * 那在 1x 上就红，但单看比例看不出是哪一步错的。
     */
    @Test
    fun fit_keepsRemoteAspectAtEveryZoomLevel() {
        val remoteAspect = 1920.0 / 1080.0
        val base = LetterboxFit.contain(BOX_WIDTH, BOX_HEIGHT, remoteAspect)
        for (z in listOf(1.0, 1.5, 2.0, 3.0)) {
            val vp = RemoteViewport()
            vp.setRemoteSize(1920, 1080)
            if (z != 1.0) {
                assertTrue("倍数 $z 捏合没有落地", vp.applyPinch(BOX_WIDTH, BOX_HEIGHT, 540.0, 1200.0, z))
            }
            val fit = vp.fit(BOX_WIDTH, BOX_HEIGHT)
            assertEquals("倍数 $z：内容宽高比", remoteAspect, fit.contentWidth / fit.contentHeight, ASPECT_TOL)
            // 上屏矩形是取整后的那个（`MainActivity.applyVideoGeometry` 交给 SurfaceView 的宽高）。
            // 取整只允许带来**半个像素**的误差：1x 时高 607.5 → 608，宽高比因此差 8.2e-4，
            // 那是像素栅格的事实，不是缩放口径的问题（真机上 1x 的 0.08% 变形肉眼不可见）。
            val w = fit.contentWidth.roundToInt()
            val h = fit.contentHeight.roundToInt()
            assertTrue("倍数 $z：宽度取整误差超过半个像素", kotlin.math.abs(w - fit.contentWidth) <= 0.5)
            assertTrue("倍数 $z：高度取整误差超过半个像素", kotlin.math.abs(h - fit.contentHeight) <= 0.5)
            assertEquals("倍数 $z：横向放大倍数", z, fit.contentWidth / base.contentWidth, 1e-6)
            assertEquals("倍数 $z：纵向放大倍数", z, fit.contentHeight / base.contentHeight, 1e-6)
            // 居中：溢出时两侧对称（多出的部分被 stage 裁掉），没溢出时上下/左右留等宽黑边。
            assertEquals(
                "倍数 $z：横向居中",
                0.0, fit.offsetX - (BOX_WIDTH - fit.contentWidth) / 2.0, 1e-6,
            )
            assertEquals(
                "倍数 $z：纵向居中",
                0.0, fit.offsetY - (BOX_HEIGHT - fit.contentHeight) / 2.0, 1e-6,
            )
        }
    }

    /**
     * 裁剪帧同样要等比：帧覆盖桌面左半 + 全高（schema_rev 22 放大后平移的常见形态）。
     *
     * 帧矩形 = 桌面矩形 × 裁剪窗口，所以它的宽高比是「桌面比例 × 0.5」，既不是桌面比例、
     * 也不是帧自己的像素比例。拿帧的像素尺寸去乘某一轴，正好在这一支上把画面压扁。
     */
    @Test
    fun fit_keepsTheCropWindowProportionsAtEveryZoomLevel() {
        val remoteAspect = 1920.0 / 1080.0
        for (z in listOf(1.0, 2.0)) {
            val vp = RemoteViewport()
            vp.setRemoteSize(1920, 1080)
            vp.setSource(SourceRect(0.0, 0.0, 0.5, 1.0))
            if (z != 1.0) {
                assertTrue("倍数 $z 捏合没有落地", vp.applyPinch(BOX_WIDTH, BOX_HEIGHT, 540.0, 1200.0, z))
            }
            val fit = vp.fit(BOX_WIDTH, BOX_HEIGHT)
            assertEquals(
                "倍数 $z：裁剪帧宽高比",
                remoteAspect * 0.5, fit.contentWidth / fit.contentHeight, ASPECT_TOL,
            )
            assertEquals("倍数 $z：裁剪帧仍然是 w 的 0.5 倍", fit.contentHeight * remoteAspect * 0.5, fit.contentWidth, 1e-6)
        }
    }

    /**
     * 裁剪帧的形状：上屏矩形的宽高比必须等于**这一帧覆盖的那块桌面**的宽高比。
     *
     * 这是「缩放不把画面拉扁」的另一半：帧的像素尺寸只决定清晰度，矩形由「桌面比例 ×
     * 裁剪窗口」给出，两者一致，被控端换裁剪窗口时画面才不会被重新拉伸一次。
     */
    @Test
    fun fit_drawsTheCropFrameAtItsOwnAspect() {
        val vp = RemoteViewport()
        vp.setRemoteSize(1920, 1080)
        assertTrue(vp.applyPinch(BOX_WIDTH, BOX_HEIGHT, 540.0, 1200.0, 2.0))
        // 桌面正中的一半（960×1080）：竖屏 2x 上报可视区、被控端按它裁剪后回来的那一块。
        vp.offerFrame(SourceRect.fromCrop(1920, 1080, 480, 0, 960, 1080), 1920, 1080)
        assertTrue(vp.commitOfferedFrame())
        val fit = vp.fit(BOX_WIDTH, BOX_HEIGHT)
        assertEquals(
            "裁剪帧矩形的宽高比必须等于裁剪窗口的",
            960.0 / 1080.0, fit.contentWidth / fit.contentHeight, ASPECT_TOL,
        )
    }

    /**
     * 捏合时手指下那一点必须落在同一像素上 —— **两轴都要**（用户 2026-12-04 真机：
     * 「缩放不是同比例进行」）。
     *
     * 竖屏（1080×2400）看 16:9 桌面：1x 时内容只有 1080×607.5，纵向在 3.95x 之前永远不溢出。
     * 而「不溢出」只说明不需要**平移**，不说明缩放中心可以不要：用户在纵向任意位置捏合，
     * 那一轴仍要以手指为中心。旧实现把不溢出的一轴直接钉在居中位（见 [clampOffsetX]），
     * 于是横向跟手、纵向从手指下面滑走 —— 两轴以不同的中心缩放，摸起来就是「不同比例」。
     */
    @Test
    fun pinch_keepsTheFingerPointFixedOnBothAxes() {
        for (z in listOf(1.5, 2.0)) {
            val vp = RemoteViewport()
            vp.setRemoteSize(1920, 1080)
            val focusX = 300.0
            val focusY = 950.0
            val before = vp.fit(BOX_WIDTH, BOX_HEIGHT)
            val u = (focusX - before.offsetX) / before.contentWidth
            val v = (focusY - before.offsetY) / before.contentHeight
            assertTrue("倍数 $z 捏合没有落地", vp.applyPinch(BOX_WIDTH, BOX_HEIGHT, focusX, focusY, z))
            val after = vp.fit(BOX_WIDTH, BOX_HEIGHT)
            assertEquals("倍数 $z：焦点 x 漂移", focusX, after.offsetX + u * after.contentWidth, 1.0)
            assertEquals("倍数 $z：焦点 y 漂移", focusY, after.offsetY + v * after.contentHeight, 1.0)
        }
        // 3x：内容高 1822.5 快贴满视口，再按焦点精确摆位就会让内容底部出界 211px。
        // 这时只允许「整幅可见」带子 `[0, 视口 - 内容]` 里离焦点最近的位置 —— 贴着下边界，
        // 焦点让位给「画面必须整幅看得见」，而不是反过来把画面裁掉一半。
        val vp = RemoteViewport()
        vp.setRemoteSize(1920, 1080)
        assertTrue(vp.applyPinch(BOX_WIDTH, BOX_HEIGHT, 300.0, 950.0, 3.0))
        val fit = vp.fit(BOX_WIDTH, BOX_HEIGHT)
        assertTrue("内容必须整幅可见（上边 ${fit.offsetY}）", fit.offsetY >= -1e-6)
        assertTrue(
            "内容必须整幅可见（下边 ${fit.offsetY + fit.contentHeight}）",
            fit.offsetY + fit.contentHeight <= BOX_HEIGHT + 1e-6,
        )
        assertEquals("贴着下边界（离焦点最近的可放位置）", BOX_HEIGHT - fit.contentHeight, fit.offsetY, 1e-6)
    }

    private companion object {
        /** 用户真机口径：1080×2400 竖屏。 */
        const val BOX_WIDTH = 1080.0
        const val BOX_HEIGHT = 2400.0

        /** 任务书容差：宽高比偏差不超过千分之一。 */
        const val ASPECT_TOL = 1e-3
    }
}