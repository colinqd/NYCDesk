package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 边缘自动平移的纯函数单测。
 *
 * 真机只能看「画面有没有跟着动」，而「推力随深度线性」「带子里才推」「可见区是内容∩控件」
 * 这些会被用户直接感觉到的规则，只能在 JVM 里钉住。
 */
class EdgeAutoPanTest {

    private val w = 1000f
    private val h = 2000f

    @Test
    fun pushIsZeroOutsideTheBandAndAtTheInnerEdge() {
        // 正中：不该推（否则正常移光标时画面一直在飘）。
        assertEquals(0f, EdgeAutoPan.push(w / 2, h / 2, w, h).x, 1e-4f)
        // 带子内边界（15% = 150px）：深度 0，恰好不推。
        assertEquals(0f, EdgeAutoPan.push(150f, h / 2, w, h).x, 1e-4f)
        assertEquals(0f, EdgeAutoPan.push(w - 150f, h / 2, w, h).x, 1e-4f)
        assertFalse(EdgeAutoPan.push(w / 2, h / 2, w, h).active)
    }

    @Test
    fun pushGrowsLinearlyToTheEdge() {
        // 左边缘：深度 -1；带子中点（75px）：深度 -0.5。线性是任务书要求的口径。
        assertEquals(-1f, EdgeAutoPan.push(0f, h / 2, w, h).x, 1e-4f)
        assertEquals(-0.5f, EdgeAutoPan.push(75f, h / 2, w, h).x, 1e-4f)
        // 右边缘与底边同理（正方向 = 往右/往下推）。
        assertEquals(1f, EdgeAutoPan.push(w, h / 2, w, h).x, 1e-4f)
        assertEquals(1f, EdgeAutoPan.push(w / 2, h, w, h).y, 1e-4f)
        // 压出画面（夹到 1）：手指滑到屏幕外时不该推出更快的速度。
        assertEquals(1f, EdgeAutoPan.push(w + 500f, h / 2, w, h).x, 1e-4f)
    }

    @Test
    fun perFrameIsProportionalToDepthAndTime() {
        val push = EdgeAutoPan.Push(x = 1f, y = 0f)
        // 满深度、600dp/s、16ms、density=1 → 9.6px 一帧。
        assertEquals(9.6f, EdgeAutoPan.perFrame(push, 16L, 1f).first, 1e-3f)
        // 时间翻倍则位移翻倍；深度减半则位移减半。
        assertEquals(19.2f, EdgeAutoPan.perFrame(push, 32L, 1f).first, 1e-3f)
        assertEquals(4.8f, EdgeAutoPan.perFrame(EdgeAutoPan.Push(0.5f, 0f), 16L, 1f).first, 1e-3f)
        // 没推力/没时间/没密度换算：一像素都不挪。
        assertEquals(0f, EdgeAutoPan.perFrame(EdgeAutoPan.Push(), 16L, 1f).first, 1e-6f)
        assertEquals(0f, EdgeAutoPan.perFrame(push, 0L, 1f).first, 1e-6f)
    }

    /**
     * 交给 applyPan 的步长必须与推力**反号**。
     *
     * 这是「顶右边要看见右边」的唯一判据。同号喂进去时，顶右边会把左边的内容送过来：
     * 2026-11-28 真机 4x 竖屏实测 pan 推到 +777（slack 1620）时远端光标从 59.7% 被挤到 52.3%，
     * 用户报的「只能拖到一边边界」就是这么来的。
     */
    @Test
    fun panStepPointsTheViewportInThePushDirection() {
        // 顶右边缘：视口要往右走 = 内容往左退 = applyPan 的 dx < 0。
        assertTrue("顶右边必须给负 dx", EdgeAutoPan.panStep(EdgeAutoPan.Push(1f, 0f), 16L, 1f).first < 0f)
        // 顶左边缘：dx > 0（内容右移 = 视口左移）。
        assertTrue("顶左边必须给正 dx", EdgeAutoPan.panStep(EdgeAutoPan.Push(-1f, 0f), 16L, 1f).first > 0f)
        // 顶底边：dy < 0；顶顶边：dy > 0。两轴各自独立。
        assertTrue("顶底边必须给负 dy", EdgeAutoPan.panStep(EdgeAutoPan.Push(0f, 1f), 16L, 1f).second < 0f)
        assertTrue("顶顶边必须给正 dy", EdgeAutoPan.panStep(EdgeAutoPan.Push(0f, -1f), 16L, 1f).second > 0f)
        // 量值与 perFrame 逐个相等（只反号，不改速度）。
        val push = EdgeAutoPan.Push(0.4f, -0.7f)
        val (fx, fy) = EdgeAutoPan.perFrame(push, 24L, 2.75f)
        val (sx, sy) = EdgeAutoPan.panStep(push, 24L, 2.75f)
        assertEquals(-fx, sx, 1e-6f)
        assertEquals(-fy, sy, 1e-6f)
        // 零推力仍是零（不是 -0 之外的任何东西）。
        assertEquals(0f, EdgeAutoPan.panStep(EdgeAutoPan.Push(), 16L, 1f).first, 0f)
    }

    @Test
    fun visibleBoxIsContentIntersectedWithViewport() {
        // 1x + 上下黑边（内容 1000×600 居中于 1000×2000）：可见区的边是**内容**的边。
        val letterboxed = EdgeAutoPan.visibleBox(1000f, 2000f, 0f, 700f, 1000f, 600f)
        assertEquals(0f, letterboxed.left, 1e-4f)
        assertEquals(700f, letterboxed.top, 1e-4f)
        assertEquals(600f, letterboxed.height, 1e-4f)
        // 放大后内容超出控件（2160×1214，左上角 -540,593）：可见区被控件裁住。
        val zoomed = EdgeAutoPan.visibleBox(1000f, 2000f, -540f, 593f, 2160f, 1214f)
        assertEquals(0f, zoomed.left, 1e-4f)
        assertEquals(1000f, zoomed.width, 1e-4f)
        assertFalse(zoomed.isEmpty)
        // 手指在**可见区**左边缘（纵向居中）：推力朝左，纵向不推。
        val push = EdgeAutoPan.pushIn(0f, 1000f, letterboxed)
        assertEquals(-1f, push.x, 1e-4f)
        assertEquals(0f, push.y, 1e-4f)
        // 在黑边里（可见区之外）不算「推到边」：纵向推力按夹到 1 处理，横向才是用户在看的那条边。
        assertEquals(1f, EdgeAutoPan.pushIn(500f, 1800f, letterboxed).y, 1e-4f)
    }
}
