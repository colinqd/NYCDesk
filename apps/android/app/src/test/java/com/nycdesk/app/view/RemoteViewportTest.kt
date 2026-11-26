package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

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
            val u = ((fx - before.offsetX) / before.contentWidth).coerceIn(0.0, 1.0)
            val v = ((fy - before.offsetY) / before.contentHeight).coerceIn(0.0, 1.0)
            // 期望值是「手指下那一点在缩放前的位置」——锚点落在黑边里时会被夹到画面边缘，
            // 那时手指与内容的对应点不是同一个像素，拿 (fx, fy) 当期望会把夹取判成漂移。
            val (expectedX, expectedY) = pointAt(before, u, v)
            assertTrue(viewport.applyPinch(boxWidth, boxHeight, fx, fy, 1.25))
            assertPixelNear(
                expectedX, expectedY, viewport.fit(boxWidth, boxHeight), u, v, 0.01,
                "放大 @($fx,$fy)",
            )
            assertTrue(viewport.applyPinch(boxWidth, boxHeight, fx, fy, 1 / 1.25))
            assertPixelNear(
                expectedX, expectedY, viewport.fit(boxWidth, boxHeight), u, v, 0.01,
                "缩回 @($fx,$fy)",
            )
        }
        val fit = viewport.fit(boxWidth, boxHeight)
        val base = LetterboxFit.contain(boxWidth, boxHeight, 2560.0 / 1080.0)
        assertEquals(base.contentWidth, fit.contentWidth, 1e-6)
        assertEquals(base.offsetX, fit.offsetX, 1e-6)
        assertEquals(base.offsetY, fit.offsetY, 1e-6)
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
}
