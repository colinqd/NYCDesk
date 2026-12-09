package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 摄像头画中画的几何（2026-12-09：用户「点击摄像头后没有视频界面和画面」）。
 *
 * 这些断言守的是三件用户能看见的事实：
 *   1. 小窗**在屏幕内**（转屏/分屏把 stage 压窄时也不许跑出去 —— 它没有第二块地方可以拖回来）；
 *   2. 小窗**不被拉伸**（640x480 的帧进 16:9 的框，脸会变扁）；
 *   3. 小窗**不挡中间**（贴右上角，且不超过半屏高）。
 *
 * 怎么让它红：把 [CameraPreviewLayout.rect] 的 `left` 改成 `stageW - width`（贴到右边缘、
 * 丢掉边距）→「右边缘留边距」那条红；把 `height = width / safeAspect` 改成 `height = width * 9 / 16`
 * →「按真实宽高比」那条红；把 `top` 改成 `0` →「顶部留边距」那条红。
 */
class CameraPreviewLayoutTest {

    private val density = 2.0f // 360dp 宽的手机 ≈ 720px；数字好算

    @Test
    fun `宽屏 stage 上小窗贴右上角并留边距`() {
        val rect = CameraPreviewLayout.rect(720, 1600, 4f / 3f, density)
        assertFalse(rect.isEmpty)
        assertEquals("右边距 12dp", 24, 720 - rect.left - rect.width)
        assertEquals("顶边距 12dp", 24, rect.top)
        assertEquals("宽度 = 38% 的 stage", (720 * 0.38f).toInt(), rect.width)
        assertEquals("高度按 4:3", (rect.width / (4f / 3f)).toInt(), rect.height)
    }

    @Test
    fun `按解码出来的真实宽高比摆，不许把帧压扁`() {
        val wide = CameraPreviewLayout.rect(1080, 2000, 16f / 9f, 3.0f)
        assertEquals("16:9 的帧高度 = 宽度 / (16/9)", (wide.width / (16f / 9f)).toInt(), wide.height)
        val square = CameraPreviewLayout.rect(1080, 2000, 1f, 3.0f)
        assertEquals("1:1 的帧高度 = 宽度", square.width, square.height)
        assertTrue("同一个 stage 上，更宽的帧要更矮", wide.height < square.height)
    }

    @Test
    fun `宽高比非法时退回 4比3，而不是算出负数或 0`() {
        val zero = CameraPreviewLayout.rect(720, 1600, 0f, density)
        val nan = CameraPreviewLayout.rect(720, 1600, Float.NaN, density)
        val negative = CameraPreviewLayout.rect(720, 1600, -3f, density)
        val expected = CameraPreviewLayout.rect(720, 1600, CameraPreviewLayout.DEFAULT_ASPECT, density)
        assertEquals(expected, zero)
        assertEquals(expected, nan)
        assertEquals(expected, negative)
        assertTrue("任何输入都要给出正尺寸", zero.width > 0 && zero.height > 0)
    }

    @Test
    fun `矮宽 stage 时先保比例再缩高度，且永远落在 stage 内`() {
        // 分屏/小窗模式：stage 只有 800x300。按 38% 算出来的高度会超过半屏（150），必须缩。
        val rect = CameraPreviewLayout.rect(800, 300, 4f / 3f, density)
        assertEquals("高度被压到半屏", 150, rect.height)
        assertTrue("缩高度时宽度跟着比例走（不压扁）：${rect.width}", kotlin.math.abs(rect.width - 200) <= 1)
        assertTrue("右侧不越界", rect.left + rect.width <= 800)
        assertTrue("底部不越界", rect.top + rect.height <= 300)
    }

    @Test
    fun `窄 stage 上小窗仍在屏内且不超半屏高`() {
        val rect = CameraPreviewLayout.rect(300, 420, 4f / 3f, density)
        assertTrue("高度不超过半屏", rect.height <= 210)
        assertTrue("左侧不越界", rect.left >= 0)
        assertTrue("右侧不越界", rect.left + rect.width <= 300)
        assertTrue("底部不越界", rect.top + rect.height <= 420)
        // 比例是算出来的，不是四舍五入的常数：允许 1px 的取整误差。
        assertTrue(
            "宽度与高度保持 4:3：${rect.width}x${rect.height}",
            kotlin.math.abs(rect.width - rect.height * (4f / 3f)) <= 1.5f,
        )
    }

    @Test
    fun `大屏上宽度封顶，不把小窗放大成第二个画面`() {
        // 平板 1600dp 宽：38% 会是 600dp，比桌面主体还抢眼；上限 360dp。
        val rect = CameraPreviewLayout.rect(3200, 2000, 4f / 3f, density)
        assertEquals((CameraPreviewLayout.MAX_WIDTH_DP * density).toInt(), rect.width)
    }

    @Test
    fun `stage 还没测量时给出空矩形，调用方据此跳过摆放`() {
        assertTrue(CameraPreviewLayout.rect(0, 0, 4f / 3f, density).isEmpty)
        assertTrue(CameraPreviewLayout.rect(-10, 800, 4f / 3f, density).isEmpty)
    }
}
