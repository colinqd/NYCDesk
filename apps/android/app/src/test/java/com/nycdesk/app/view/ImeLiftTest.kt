package com.nycdesk.app.view

import org.junit.Assert.*
import org.junit.Test

/**
 * 系统输入法（IME）弹出时的视口避让（NYCD-481，方案 B）。
 *
 * 两层都钉：
 *   * [ImeLift] 纯数学：盒子几何（键盘浮层 / adjustResize 压矮两种系统行为）、
 *     关注点映射到键盘上方、clamp（顶部不越界 / 不超内容余量）、高键盘退回整幅 fit；
 *   * [RemoteViewport] 同源集成：不改缩放、触控归一化与画面同源、捏合/平移/复位一致、
 *     收起后 lift 精确清零并回到弹出前的逐位几何。
 */
class ImeLiftTest {

    private val boxW = 1080.0
    private val boxH = 2400.0
    private val visibleH = 1400.0
    private val marginPx = 72.0

    private fun portraitViewport(): RemoteViewport = RemoteViewport().apply {
        setRemoteSize(1920, 1080)
    }

    private fun focusScreenY(fit: LetterboxFit, v: Double): Double =
        fit.offsetY + v * fit.contentHeight

    // ---------- ImeLift 纯数学 ----------

    @Test
    fun `keyboardBox_键盘浮在stage上时完整高度不变`() {
        val box = ImeLift.keyboardBox(
            stageHeight = 2400.0,
            stageTopOnScreen = 0.0,
            screenHeight = 2400.0,
            imeHeight = 1000.0,
        )
        assertEquals(1400.0, box.visibleHeight, 1e-9)
        assertEquals(2400.0, box.fullHeight, 1e-9)
        assertEquals(1000.0, box.overlapPx, 1e-9)
    }

    @Test
    fun `keyboardBox_adjustResize压矮stage时完整高度恢复`() {
        val box = ImeLift.keyboardBox(
            stageHeight = 1400.0,
            stageTopOnScreen = 0.0,
            screenHeight = 2400.0,
            imeHeight = 1000.0,
        )
        assertEquals(1400.0, box.visibleHeight, 1e-9)
        assertEquals(2400.0, box.fullHeight, 1e-9)
        assertEquals(0.0, box.overlapPx, 1e-9)
    }

    @Test
    fun `keyboardBox_状态栏偏移与收起`() {
        val offset = ImeLift.keyboardBox(2316.0, 84.0, 2400.0, 900.0)
        assertEquals(1416.0, offset.visibleHeight, 1e-9)
        assertEquals(2316.0, offset.fullHeight, 1e-9)
        assertEquals(900.0, offset.overlapPx, 1e-9)

        val hidden = ImeLift.keyboardBox(2400.0, 0.0, 2400.0, 0.0)
        assertEquals(2400.0, hidden.visibleHeight, 1e-9)
        assertEquals(2400.0, hidden.fullHeight, 1e-9)
        assertEquals(0.0, hidden.overlapPx, 1e-9)

        val empty = ImeLift.keyboardBox(0.0, 0.0, 2400.0, 1000.0)
        assertEquals(0.0, empty.visibleHeight, 1e-9)
        assertEquals(0.0, empty.fullHeight, 1e-9)
    }

    @Test
    fun `fallbackToVisibleFit_键盘盖住一半以上才退回整幅fit`() {
        assertFalse(ImeLift.fallbackToVisibleFit(2400.0, 1400.0))
        assertFalse(ImeLift.fallbackToVisibleFit(2400.0, 1201.0))
        assertTrue(ImeLift.fallbackToVisibleFit(2400.0, 1200.0))
        assertTrue(ImeLift.fallbackToVisibleFit(1080.0, 480.0))
        assertTrue(ImeLift.fallbackToVisibleFit(1000.0, 0.0))
        assertTrue(ImeLift.fallbackToVisibleFit(0.0, 0.0))
        assertFalse(ImeLift.fallbackToVisibleFit(1000.0, 1000.0))
    }

    @Test
    fun `liftPx_把关注点映射到键盘上方留一行余量`() {
        val lift = ImeLift.liftPx(607.5, 896.25, visibleH, focusV = 0.9, marginPx = marginPx)
        assertEquals(115.0, lift, 1e-9)
        val focusAfter = 896.25 + 0.9 * 607.5 - lift
        assertEquals(visibleH - marginPx, focusAfter, 1e-9)
    }

    @Test
    fun `liftPx_关注点本来就在可见区就不动`() {
        assertEquals(0.0, ImeLift.liftPx(607.5, 896.25, visibleH, focusV = 0.5, marginPx = marginPx), 1e-9)
        assertEquals(0.0, ImeLift.liftPx(607.5, 896.25, visibleH, focusV = 0.0, marginPx = marginPx), 1e-9)
    }

    @Test
    fun `liftPx_整幅放得下时顶部不越界`() {
        // 内容 690 高、可见区 700：关注点在最底部，目标 628；期望上移 217 会顶出顶部，夹到 155。
        val lift = ImeLift.liftPx(690.0, 155.0, visibleHeight = 700.0, focusV = 1.0, marginPx = marginPx)
        assertEquals(155.0, lift, 1e-9)
        assertEquals(0.0, 155.0 - lift, 1e-9)
        val focusAfter = 155.0 + 690.0 - lift
        assertTrue("关注点仍在可见区：$focusAfter", focusAfter <= 700.0)
    }

    @Test
    fun `liftPx_内容比可见区高时允许顶出顶部以露出关注点`() {
        val lift = ImeLift.liftPx(1300.0, 50.0, visibleHeight = 1000.0, focusV = 1.0, marginPx = 60.0)
        assertEquals(410.0, lift, 1e-9)
        val topAfter = 50.0 - lift
        assertEquals(-360.0, topAfter, 1e-9)
        assertEquals(940.0, topAfter + 1300.0, 1e-9)
    }

    @Test
    fun `liftPx_关注点在屏幕上方或余量过大时不产生异常`() {
        assertEquals(0.0, ImeLift.liftPx(1300.0, -100.0, 1000.0, focusV = 0.0, marginPx = 60.0), 1e-9)
        val clampedMargin = ImeLift.liftPx(600.0, 200.0, 1000.0, focusV = 1.0, marginPx = 10000.0)
        // 余量夹到可见区 25% = 250，目标 750；focusY 800 → 上移 50。
        assertEquals(50.0, clampedMargin, 1e-9)
        assertEquals(0.0, ImeLift.liftPx(Double.NaN, 0.0, 1000.0, 0.5, 72.0), 1e-9)
        assertEquals(0.0, ImeLift.liftPx(600.0, 0.0, Double.NaN, 0.5, 72.0), 1e-9)
        assertEquals(0.0, ImeLift.liftPx(600.0, 0.0, 0.0, 0.5, 72.0), 1e-9)
    }

    // ---------- RemoteViewport 同源集成 ----------

    @Test
    fun `键盘弹出保持缩放只上移关注点`() {
        val viewport = portraitViewport()
        val before = viewport.fit(boxW, boxH)
        val changed = viewport.setKeyboardLift(boxW, boxH, visibleH, focusV = 0.9, marginPx = marginPx)
        assertTrue("键盘出现必须报告几何变化", changed)
        val after = viewport.fit(boxW, boxH)

        assertEquals("缩放不变", 1.0, viewport.scale, 1e-12)
        assertEquals("内容宽不变", before.contentWidth, after.contentWidth, 1e-9)
        assertEquals("内容高不变", before.contentHeight, after.contentHeight, 1e-9)
        assertEquals("横向不动", before.offsetX, after.offsetX, 1e-9)
        assertEquals(115.0, viewport.keyboardLiftPx, 1e-9)
        assertEquals(before.offsetY - 115.0, after.offsetY, 1e-9)
        assertEquals(visibleH - marginPx, focusScreenY(after, 0.9), 1e-9)
        assertTrue(viewport.keyboardActive)
        assertTrue(viewport.isKeyboardLifted)
        assertFalse(viewport.keyboardFallback)
    }

    @Test
    fun `关注点已在可见区时不上移`() {
        val viewport = portraitViewport()
        val before = viewport.fit(boxW, boxH)
        assertTrue(viewport.setKeyboardLift(boxW, boxH, visibleH, focusV = 0.5, marginPx = marginPx))
        val after = viewport.fit(boxW, boxH)
        assertEquals(0.0, viewport.keyboardLiftPx, 1e-12)
        assertFalse(viewport.isKeyboardLifted)
        assertEquals(before.offsetY, after.offsetY, 1e-12)
        assertEquals(before.contentHeight, after.contentHeight, 1e-12)
    }

    @Test
    fun `键盘收起后lift精确清零并回到弹出前几何`() {
        val viewport = portraitViewport()
        val before = viewport.fit(boxW, boxH)
        viewport.setKeyboardLift(boxW, boxH, visibleH, focusV = 0.9, marginPx = marginPx)
        assertTrue(viewport.keyboardLiftPx > 0.0)

        assertTrue(viewport.clearKeyboard())
        assertFalse(viewport.keyboardActive)
        assertEquals(0.0, viewport.keyboardLiftPx, 0.0)
        assertFalse(viewport.isKeyboardLifted)
        val after = viewport.fit(boxW, boxH)
        assertEquals(before.offsetX, after.offsetX, 0.0)
        assertEquals(before.offsetY, after.offsetY, 0.0)
        assertEquals(before.contentWidth, after.contentWidth, 0.0)
        assertEquals(before.contentHeight, after.contentHeight, 0.0)
        assertFalse("重复收起无变化", viewport.clearKeyboard())
    }

    @Test
    fun `触控归一化与上移后的画面同源`() {
        val viewport = portraitViewport()
        viewport.setKeyboardLift(boxW, boxH, visibleH, focusV = 0.9, marginPx = marginPx)
        val fit = viewport.fit(boxW, boxH)
        val targetY = fit.offsetY + 0.9 * fit.contentHeight
        val (nx, ny) = fit.normalize(boxW / 2.0, targetY)
        assertEquals(5000, nx)
        assertEquals("关注点归一化回原远端位置", 9000.0, ny.toDouble(), 1.0)

        val unlifted = portraitViewport().fit(boxW, boxH)
        val (_, oldY) = unlifted.normalize(boxW / 2.0, targetY)
        assertTrue("上移前同一屏幕点应落在更靠上的内容", oldY < ny - 1000)
    }

    @Test
    fun `放大态键盘弹出不改缩放且关注点可见`() {
        val viewport = portraitViewport()
        viewport.applyPinch(boxW, boxH, boxW / 2, boxH / 2, 2.0)
        val before = viewport.fit(boxW, boxH)
        assertTrue(viewport.setKeyboardLift(boxW, boxH, visibleH, focusV = 0.95, marginPx = marginPx))
        val after = viewport.fit(boxW, boxH)

        assertEquals(2.0, viewport.scale, 1e-12)
        assertEquals(before.contentWidth, after.contentWidth, 1e-9)
        assertEquals(before.contentHeight, after.contentHeight, 1e-9)
        assertEquals(before.offsetX, after.offsetX, 1e-9)
        assertEquals(418.75, viewport.keyboardLiftPx, 1e-9)
        assertEquals(visibleH - marginPx, focusScreenY(after, 0.95), 1e-9)
        assertTrue("顶部仍在屏幕内", after.offsetY >= -1e-9)
    }

    @Test
    fun `键盘太高时退回按可见区整幅fit`() {
        val viewport = RemoteViewport().apply { setRemoteSize(1920, 1080) }
        val changed = viewport.setKeyboardLift(2400.0, 1080.0, 480.0, focusV = 0.9, marginPx = marginPx)
        assertTrue(changed)
        val fit = viewport.fit(2400.0, 1080.0)
        assertTrue(viewport.keyboardFallback)
        assertEquals(0.0, viewport.keyboardLiftPx, 1e-12)
        assertEquals("退回整幅也不改 scale 字段", 1.0, viewport.scale, 1e-12)
        assertEquals("整幅落在可见区内", 480.0, fit.contentHeight, 1e-6)
        assertEquals(853.3333333333334, fit.contentWidth, 1e-6)
        assertEquals(0.0, fit.offsetY, 1e-9)
        assertTrue(fit.offsetY + fit.contentHeight <= 480.0 + 1e-9)
    }

    @Test
    fun `键盘弹出后捏合锚点仍落在手指下`() {
        val viewport = portraitViewport()
        viewport.setKeyboardLift(boxW, boxH, visibleH, focusV = 0.9, marginPx = marginPx)
        val before = viewport.fit(boxW, boxH)
        val focusX = boxW / 2
        val focusY = 1000.0
        val u = (focusX - before.offsetX) / before.contentWidth
        val v = (focusY - before.offsetY) / before.contentHeight

        assertTrue(viewport.applyPinch(boxW, boxH, focusX, focusY, 1.5))
        val after = viewport.fit(boxW, boxH)
        assertEquals(1.5, viewport.scale, 1e-12)
        assertEquals(115.0, viewport.keyboardLiftPx, 1e-9)
        assertEquals(focusX, after.offsetX + u * after.contentWidth, 1e-6)
        assertEquals(focusY, after.offsetY + v * after.contentHeight, 1e-6)
    }

    @Test
    fun `键盘弹出后双指平移仍跟手且不重算lift`() {
        val viewport = portraitViewport()
        viewport.applyPinch(boxW, boxH, boxW / 2, boxH / 2, 4.0)
        viewport.setKeyboardLift(boxW, boxH, visibleH, focusV = 0.9, marginPx = marginPx)
        val lift = viewport.keyboardLiftPx
        val before = viewport.fit(boxW, boxH)
        assertEquals(844.0, lift, 1e-9)

        assertTrue(viewport.applyPan(boxW, boxH, 0.0, 10.0))
        val after = viewport.fit(boxW, boxH)
        assertEquals(lift, viewport.keyboardLiftPx, 0.0)
        assertEquals(before.offsetY + 10.0, after.offsetY, 1e-6)
        assertEquals(before.contentHeight, after.contentHeight, 1e-9)
        assertEquals(4.0, viewport.scale, 1e-12)
    }

    @Test
    fun `复位后按新几何重算lift`() {
        val viewport = portraitViewport()
        viewport.applyPinch(boxW, boxH, boxW / 2, boxH / 2, 2.0)
        viewport.setKeyboardLift(boxW, boxH, visibleH, focusV = 0.95, marginPx = marginPx)
        val zoomedLift = viewport.keyboardLiftPx
        assertEquals(418.75, zoomedLift, 1e-9)

        viewport.reset()
        val fit = viewport.fit(boxW, boxH)
        assertEquals(1.0, viewport.scale, 1e-12)
        assertEquals(145.375, viewport.keyboardLiftPx, 1e-9)
        assertTrue(zoomedLift != viewport.keyboardLiftPx)
        assertEquals(visibleH - marginPx, focusScreenY(fit, 0.95), 1e-9)
    }

    @Test
    fun `键盘开着时点新关注点会重算上移`() {
        val viewport = portraitViewport()
        viewport.setKeyboardLift(boxW, boxH, visibleH, focusV = 0.9, marginPx = marginPx)
        assertTrue(viewport.keyboardLiftPx > 0.0)
        assertTrue(viewport.setKeyboardLift(boxW, boxH, visibleH, focusV = 0.2, marginPx = marginPx))
        assertEquals(0.0, viewport.keyboardLiftPx, 1e-12)
        assertEquals(896.25, viewport.fit(boxW, boxH).offsetY, 1e-9)
    }

    @Test
    fun `adjustResize压矮stage与键盘浮层两种行为得到同一份几何`() {
        val floating = portraitViewport()
        floating.setKeyboardLift(boxW, 2400.0, 1400.0, focusV = 0.9, marginPx = marginPx)
        val resized = portraitViewport()
        val box = ImeLift.keyboardBox(1400.0, 0.0, 2400.0, 1000.0)
        resized.setKeyboardLift(boxW, box.fullHeight, box.visibleHeight, focusV = 0.9, marginPx = marginPx)

        val a = floating.fit(boxW, 2400.0)
        val b = resized.fit(boxW, 1400.0)
        assertEquals(a.contentWidth, b.contentWidth, 1e-9)
        assertEquals(a.contentHeight, b.contentHeight, 1e-9)
        assertEquals(a.offsetY, b.offsetY, 1e-9)
        assertEquals(floating.keyboardLiftPx, resized.keyboardLiftPx, 1e-9)
        val (_, ny) = b.normalize(boxW / 2.0, visibleH - marginPx)
        assertEquals(9000.0, ny.toDouble(), 1.0)
    }

    @Test
    fun `非法键盘高度视为收起`() {
        val viewport = portraitViewport()
        assertTrue(viewport.setKeyboardLift(boxW, boxH, visibleH, focusV = 0.9, marginPx = marginPx))
        assertTrue(viewport.keyboardActive)
        assertTrue(viewport.setKeyboardLift(boxW, boxH, 0.0, focusV = 0.9, marginPx = marginPx))
        assertFalse(viewport.keyboardActive)
        assertEquals(0.0, viewport.keyboardLiftPx, 0.0)
        assertFalse(viewport.setKeyboardLift(boxW, boxH, boxH, focusV = 0.9, marginPx = marginPx))
        assertFalse(viewport.keyboardActive)
    }
}
