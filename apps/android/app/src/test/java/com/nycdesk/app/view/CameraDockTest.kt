package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 摄像头小窗拖动的几何判据（用户 2026-12-12：小窗要能浮动，别让误触把画面弄没了）。
 *
 * 每个用例都对着一条「会在真机上出事」的场景写，不是对着实现写。
 */
class CameraDockTest {

    @Test
    fun `零位移保持默认位置`() {
        val out = CameraDock.clamp(
            CameraDockOffset(0, 0), baseLeft = 400, baseTop = 20,
            panelWidth = 200, panelHeight = 160, stageWidth = 1080, stageHeight = 2000,
        )
        assertEquals(0, out.dx)
        assertEquals(0, out.dy)
        assertTrue(out.isZero)
    }

    @Test
    fun `往右下拖不会被夹住`() {
        val out = CameraDock.clamp(
            CameraDockOffset(120, 300), baseLeft = 400, baseTop = 20,
            panelWidth = 200, panelHeight = 160, stageWidth = 1080, stageHeight = 2000,
        )
        assertEquals(120, out.dx)
        assertEquals(300, out.dy)
    }

    @Test
    fun `拖到右边外面时贴着右边缘停下`() {
        // 小窗 200 宽、stage 1080：base 400 + dx 900 会让右边缘跑到 1500（屏幕外 420px）。
        val out = CameraDock.clamp(
            CameraDockOffset(900, 0), baseLeft = 400, baseTop = 20,
            panelWidth = 200, panelHeight = 160, stageWidth = 1080, stageHeight = 2000,
        )
        assertEquals("右边缘必须正好落在 stage 右边（1080-200=880）", 880 - 400, out.dx)
    }

    @Test
    fun `拖到左上外面时贴着左上角停下`() {
        val out = CameraDock.clamp(
            CameraDockOffset(-900, -900), baseLeft = 400, baseTop = 20,
            panelWidth = 200, panelHeight = 160, stageWidth = 1080, stageHeight = 2000,
        )
        assertEquals("左边缘不许小于 0", -400, out.dx)
        assertEquals("上边缘不许小于 0", -20, out.dy)
    }

    @Test
    fun `拖到下面外面时贴着下边缘停下`() {
        val out = CameraDock.clamp(
            CameraDockOffset(0, 5000), baseLeft = 400, baseTop = 20,
            panelWidth = 200, panelHeight = 160, stageWidth = 1080, stageHeight = 2000,
        )
        assertEquals(2000 - 160 - 20, out.dy)
    }

    @Test
    fun `小窗比可用区域还大时回到默认位置`() {
        // 分屏把 stage 压到 150 宽而小窗 200 宽：没有可拖的余地。
        // 这时如果继续按 clamp 算，maxLeft 会是负数 —— 面板会被推到左边外面去。
        val out = CameraDock.clamp(
            CameraDockOffset(50, 50), baseLeft = 100, baseTop = 10,
            panelWidth = 200, panelHeight = 160, stageWidth = 150, stageHeight = 2000,
        )
        assertTrue(out.isZero)
    }

    @Test
    fun `尺寸为零时不产生位移`() {
        // stage 还没测量（第一次布局前 width=0）：不能拿 0 去夹，否则用户一开小窗它就被挪到 0,0。
        val out = CameraDock.clamp(
            CameraDockOffset(80, 80), baseLeft = 400, baseTop = 20,
            panelWidth = 200, panelHeight = 160, stageWidth = 0, stageHeight = 0,
        )
        assertTrue(out.isZero)
    }

    @Test
    fun `转屏后已超出新 stage 的偏移会被拉回来`() {
        // 竖屏拖到底部（dy=1000），转横屏后 stage 只剩 600 高、小窗 160：
        // 拉回来的结果必须仍然存成「相对默认位置的偏移」，下次布局才不会越滚越远。
        val out = CameraDock.clamp(
            CameraDockOffset(0, 1000), baseLeft = 100, baseTop = 20,
            panelWidth = 200, panelHeight = 160, stageWidth = 1080, stageHeight = 600,
        )
        assertEquals(600 - 160 - 20, out.dy)
    }

    @Test
    fun `手指抖动不算拖动`() {
        // slop 通常是 8dp≈24px：按下时 1~3px 的抖动必须仍然当点击，
        // 否则「轻点一下小窗」会变成「把画面挪歪 3px」，点了等于没点。
        assertFalse(CameraDock.isDrag(2, 3, slop = 24f))
        assertFalse("正好等于斜距仍算点击", CameraDock.isDrag(24, 0, slop = 24f))
    }

    @Test
    fun `超过斜距才算拖动`() {
        assertTrue(CameraDock.isDrag(25, 0, slop = 24f))
        assertTrue("勾股距 30-40-50", CameraDock.isDrag(30, 40, slop = 24f))
        assertFalse("斜向 10-20 只有 22px", CameraDock.isDrag(10, 20, slop = 24f))
    }
}
