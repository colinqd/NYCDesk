package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import kotlin.math.abs

/**
 * letterbox 几何与坐标修正的单测。
 *
 * 覆盖意义：这是「点击落点准不准」的唯一判据。桌面端 `letterbox_fit_test.dart`
 * 用同一套口径；两端必须算出同样结果，所以这里的期望值与 Dart 侧一致。
 */
class LetterboxFitTest {

    private fun assertNorm(
        expectedX: Int,
        expectedY: Int,
        actual: Pair<Int, Int>,
        tol: Int = 1,
        reason: String = "",
    ) {
        assertTrue(
            "$reason x: 期望 $expectedX 实际 ${actual.first}",
            abs(actual.first - expectedX) <= tol,
        )
        assertTrue(
            "$reason y: 期望 $expectedY 实际 ${actual.second}",
            abs(actual.second - expectedY) <= tol,
        )
    }

    // --- contain 几何 ---

    @Test
    fun `可视区更宽时左右留黑边，高度顶满`() {
        val fit = LetterboxFit.contain(1000.0, 400.0, 16.0 / 9.0)
        assertEquals(400.0, fit.contentHeight, 1e-9)
        assertEquals(400.0 * 16 / 9, fit.contentWidth, 1e-9)
        assertEquals(0.0, fit.offsetY, 1e-9)
        assertEquals((1000.0 - 400.0 * 16 / 9) / 2, fit.offsetX, 1e-9)
    }

    @Test
    fun `可视区更高时上下留黑边，宽度顶满`() {
        val fit = LetterboxFit.contain(800.0, 800.0, 16.0 / 9.0)
        assertEquals(800.0, fit.contentWidth, 1e-9)
        assertEquals(800.0 * 9 / 16, fit.contentHeight, 1e-9)
        assertEquals(0.0, fit.offsetX, 1e-9)
    }

    @Test
    fun `比例相等时无黑边`() {
        val fit = LetterboxFit.contain(1600.0, 900.0, 16.0 / 9.0)
        assertEquals(0.0, fit.offsetX, 1e-9)
        assertEquals(0.0, fit.offsetY, 1e-9)
    }

    @Test
    fun `非法比例退化为填满，不塌成 0`() {
        for (bad in doubleArrayOf(0.0, Double.NaN, -1.5, Double.POSITIVE_INFINITY)) {
            val fit = LetterboxFit.contain(640.0, 480.0, bad)
            assertEquals("比例 $bad 时应填满", 640.0, fit.contentWidth, 1e-9)
            assertEquals(480.0, fit.contentHeight, 1e-9)
            assertFalse(fit.isEmpty)
        }
    }

    @Test
    fun `零尺寸可视区标为空且不产生除零`() {
        val fit = LetterboxFit.contain(0.0, 0.0, 16.0 / 9.0)
        assertTrue(fit.isEmpty)
        assertNorm(0, 0, fit.normalize(0.0, 0.0))
    }

    // --- 归一化必须相对内容矩形 ---

    @Test
    fun `内容区中心归一化为 5000,5000`() {
        val fit = LetterboxFit.contain(1000.0, 400.0, 16.0 / 9.0)
        assertNorm(
            5000, 5000,
            fit.normalize(fit.offsetX + fit.contentWidth / 2, fit.offsetY + fit.contentHeight / 2),
        )
    }

    @Test
    fun `内容区左上角是 0,0 而控件左上角在黑边里`() {
        val fit = LetterboxFit.contain(1000.0, 400.0, 16.0 / 9.0)
        assertNorm(0, 0, fit.normalize(fit.offsetX, fit.offsetY), reason = "内容区左上角")
        assertNorm(0, 0, fit.normalize(0.0, 0.0), reason = "黑边内应夹到边界")
    }

    @Test
    fun `内容区右下角是满量程`() {
        val fit = LetterboxFit.contain(1000.0, 400.0, 16.0 / 9.0)
        assertNorm(
            10000, 10000,
            fit.normalize(fit.offsetX + fit.contentWidth, fit.offsetY + fit.contentHeight),
        )
    }

    @Test
    fun `黑边内与控件外的坐标都被夹住，不产生越界值`() {
        val fit = LetterboxFit.contain(1000.0, 400.0, 16.0 / 9.0)
        assertNorm(0, 5000, fit.normalize(fit.offsetX / 2, 200.0))
        assertNorm(10000, 5000, fit.normalize(fit.offsetX + fit.contentWidth + 10, 200.0))
        assertNorm(0, 0, fit.normalize(-50.0, -50.0))
    }

    /**
     * Z2 验收口径：四角 + 中心 5 点，落点误差 ≤ 2% 画面宽度。
     *
     * 2% 画面宽度 = 200 个归一化单位。这里刻意用「有黑边」的场景
     * （1280x600 放 1920x1080），否则测试证明不了坐标修正确实生效。
     */
    @Test
    fun `四角加中心 5 点自检，误差不超过画面宽度 2 个百分点`() {
        val fit = LetterboxFit.contain(1280.0, 600.0, 1920.0 / 1080.0)
        assertEquals(600.0 * 16 / 9, fit.contentWidth, 0.01)

        val probes = listOf(
            Triple(0.0, 0.0, 0 to 0),
            Triple(1.0, 0.0, 10000 to 0),
            Triple(0.0, 1.0, 0 to 10000),
            Triple(1.0, 1.0, 10000 to 10000),
            Triple(0.5, 0.5, 5000 to 5000),
        )
        for ((u, v, expected) in probes) {
            val localX = fit.offsetX + u * fit.contentWidth
            val localY = fit.offsetY + v * fit.contentHeight
            val got = fit.normalize(localX, localY)
            assertTrue(
                "x 误差超 2%：期望 ${expected.first} 实际 ${got.first}",
                abs(got.first - expected.first) <= 200,
            )
            assertTrue(
                "y 误差超 2%：期望 ${expected.second} 实际 ${got.second}",
                abs(got.second - expected.second) <= 200,
            )
        }
    }

    /**
     * 反证：若按控件矩形归一化，落点会偏出 2% 门槛。
     *
     * 这条测试的作用是保证上面那条「5 点自检」真的有鉴别力——防止有人把实现
     * 简化回 `x / boxWidth` 却仍然通过测试。
     */
    @Test
    fun `误用控件矩形归一化会明显偏出阈值`() {
        val fit = LetterboxFit.contain(1280.0, 600.0, 1920.0 / 1080.0)
        val wrong = Math.round(fit.offsetX / 1280.0 * 10000).toInt()
        assertTrue("偏移应超过 200 单位，实际 $wrong", wrong > 200)
    }

    // --- 正反算互逆 ---

    @Test
    fun `任意归一化点往返一致`() {
        val fit = LetterboxFit.contain(900.0, 700.0, 4.0 / 3.0)
        for (xn in intArrayOf(0, 1, 2500, 5000, 7500, 9999, 10000)) {
            for (yn in intArrayOf(0, 3333, 5000, 6667, 10000)) {
                val (lx, ly) = fit.denormalize(xn, yn)
                assertNorm(xn, yn, fit.normalize(lx, ly), tol = 2)
            }
        }
    }

    // --- 比例与兜底 ---

    @Test
    fun `用真实分辨率算比例`() {
        assertEquals(16.0 / 9.0, LetterboxFit.aspectRatioOf(1920, 1080), 1e-9)
        assertEquals(2560.0 / 1080.0, LetterboxFit.aspectRatioOf(2560, 1080), 1e-9)
        assertEquals(9.0 / 16.0, LetterboxFit.aspectRatioOf(1080, 1920), 1e-9)
    }

    @Test
    fun `缺失或非法分辨率退回 16 比 9`() {
        assertEquals(LetterboxFit.DEFAULT_ASPECT, LetterboxFit.aspectRatioOf(null, null), 1e-9)
        assertEquals(LetterboxFit.DEFAULT_ASPECT, LetterboxFit.aspectRatioOf(0, 1080), 1e-9)
        assertEquals(LetterboxFit.DEFAULT_ASPECT, LetterboxFit.aspectRatioOf(1920, 0), 1e-9)
        assertEquals(LetterboxFit.DEFAULT_ASPECT, LetterboxFit.aspectRatioOf(-1, -1), 1e-9)
    }
}
