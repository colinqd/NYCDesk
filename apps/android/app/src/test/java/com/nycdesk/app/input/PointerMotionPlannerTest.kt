package com.nycdesk.app.input

import com.nycdesk.app.view.LetterboxFit
import org.junit.Assert.*
import org.junit.Test

/**
 * 单指位移换算的单测（JVM，无模拟器）。
 *
 * 这一组用例盯的是**真机反馈「鼠标移动无效 / 按住拖不动」的那条链**：
 * 手指每帧走 1px，增益 0.5 时换算成远端位移是 0.5px —— 逐帧四舍五入得到一整片 0，
 * 于是「手指在动、光标不动」。所以断言不看「某一帧发了什么」，而看**一段时间内的累计位移**，
 * 那才是用户能看见的东西。
 *
 * 几何用 900×600 的盒子 + 16:9 画面：内容 900×506.25、上黑边 46.875。
 * 数字取整不好看是故意的——真机上的黑边从来不是整数。
 */
class PointerMotionPlannerTest {

    private fun planner(mode: PointerMotionPlanner.Mode, gain: Double) =
        PointerMotionPlanner().apply {
            this.mode = mode
            this.gain = gain
        }

    private val fit = LetterboxFit.contain(900.0, 600.0, 16.0 / 9.0)

    /** 一帧一帧地喂位移，返回这一串帧里实际发出的位移（丢掉全 0 的帧）。 */
    private fun emitted(p: PointerMotionPlanner, frames: List<Pair<Float, Float>>): List<NormalizedDelta> =
        frames.map { (dx, dy) -> p.relativeStep(dx, dy) }.filter { it.dx != 0 || it.dy != 0 }

    // ---------- 绝对语义 ----------

    @Test
    fun `绝对模式_手指连续移动时每一帧都发出落点`() {
        val p = planner(PointerMotionPlanner.Mode.Absolute, 1.0)
        val xs = listOf(250f, 260f, 270f, 280f, 290f)
        val sent = xs.mapNotNull { x -> p.absolutePosition(fit, x, 300f) }

        assertEquals("五帧移动必须发出五个落点（一帧都不能吞）", 5, sent.size)
        assertEquals("落点必须单调递增", xs.size, sent.map { it.x }.toSet().size)
        assertTrue("落点必须随手指右移而增大", sent[0].x < sent[4].x)
        // 与几何口径逐位一致：同一个 fit，同一套归一化。
        val expected = fit.normalize(290.0, 300.0)
        assertEquals(NormalizedPoint(expected.first, expected.second), sent.last())
    }

    @Test
    fun `绝对模式_同一归一化格内抖动不重复发包`() {
        val p = planner(PointerMotionPlanner.Mode.Absolute, 1.0)
        assertNotNull(p.absolutePosition(fit, 450f, 300f))
        assertNull("同一点重发只白占带宽", p.absolutePosition(fit, 450f, 300f))
        assertNotNull("离开该格必须重新发", p.absolutePosition(fit, 460f, 300f))
    }

    @Test
    fun `绝对模式_黑边里的点夹到画面边缘`() {
        val p = planner(PointerMotionPlanner.Mode.Absolute, 1.0)
        val top = p.absolutePosition(fit, 450f, 0f)
        assertNotNull(top)
        assertEquals("上黑边里的点纵向夹到 0", 0, top!!.y)
        assertEquals("横向仍是画面中线", 5000, top.x)
    }

    // ---------- 相对语义：误差扩散 ----------

    @Test
    fun `相对模式_增益0点5每帧1px连续二十帧_必须发出十次1px位移`() {
        val p = planner(PointerMotionPlanner.Mode.Incremental, 0.5)
        val sent = emitted(p, List(20) { 1f to 0f })

        assertEquals("20 帧 × 0.5px = 10px，帧数可以少但不能是 0", 10, sent.size)
        assertEquals("累计位移必须等于真实位移", 10, sent.sumOf { it.dx })
        assertTrue("每一帧都必须是干净的 1px，而不是憋几次再跳一个大数", sent.all { it.dx == 1 && it.dy == 0 })
    }

    @Test
    fun `相对模式_一百帧慢速移动不丢累计位移`() {
        val p = planner(PointerMotionPlanner.Mode.Incremental, 0.4)
        val sent = emitted(p, List(100) { 1f to 0f })
        assertEquals("100 帧 × 0.4px = 40px", 40, sent.sumOf { it.dx })
    }

    @Test
    fun `相对模式_来回移动净位移为零_不随次数漂移`() {
        val p = planner(PointerMotionPlanner.Mode.Incremental, 0.7)
        val forwards = emitted(p, List(10) { 1f to 0f }).sumOf { it.dx }
        val backwards = emitted(p, List(10) { -1f to 0f }).sumOf { it.dx }
        // 0.7 在 double 里没有精确表示，十次累加得到 6.999…，所以十帧只走出 6px
        // 而不是 7px：余量还挂在后面（下一帧会补成 2px），长跑平均值精确、误差恒定 ≤1px。
        // 这里断言的是「不系统性丢像素」，不是「每十帧都恰好等于乘法结果」。
        assertTrue("十帧 ×0.7px 应落在 6~7px 之间，实际 $forwards", forwards in 6..7)
        assertEquals("−7px 回来，累计必须回到 0（这是「来回移动会整体漂移」的判据）", 0, forwards + backwards)
    }

    @Test
    fun `相对模式_亚像素方向也要对称_负向不靠偏置凑数`() {
        val p = planner(PointerMotionPlanner.Mode.Incremental, 0.5)
        val sent = emitted(p, List(20) { -1f to 0f })
        assertEquals(-10, sent.sumOf { it.dx })
        assertTrue(sent.all { it.dx == -1 && it.dy == 0 })
    }

    @Test
    fun `结束手势后余量清零_不把上一段的亚像素带进下一段`() {
        val p = planner(PointerMotionPlanner.Mode.Incremental, 0.5)
        assertEquals("0.5px 不够一像素", 0, p.relativeStep(1f, 0f).dx)
        p.reset()
        assertEquals("余量应随手势结束清零，下一段重新起算", 0, p.relativeStep(1f, 0f).dx)
        assertEquals("第二帧才凑够 1px", 1, p.relativeStep(1f, 0f).dx)
    }

    @Test
    fun `增益非法时退回默认增益_不产生 NaN 或天文数字`() {
        for (bad in listOf(0.0, -1.0, Double.NaN, Double.POSITIVE_INFINITY)) {
            val p = planner(PointerMotionPlanner.Mode.Incremental, bad)
            val sent = emitted(p, List(20) { 1f to 0f })
            // 退回 DEFAULT_GAIN(1.5)：20 帧 × 1px × 1.5 = 30px。
            assertEquals("gain=$bad 必须退回默认增益而不是静默冻结或爆炸", 30, sent.sumOf { it.dx })
        }
    }

    // ---------- 触摸板增益：按桌面物理宽换算，不随宿主降分辨率/裁剪漂移 ----------

    @Test
    fun `触摸板增益_1920桌面显示在1216内容宽_半屏比例换算`() {
        val gain = PointerMotionPlanner.gainFor(desktopWidthPx = 1920.0, visibleDesktopWidthPx = 1216.0)
        // 1920 / 1216 × 0.5 = 0.78947…：手指扫过 1216px 画面，光标走过 960 桌面像素（半屏）。
        assertEquals(1920.0 / 1216.0 * 0.5, gain, 1e-9)
    }

    @Test
    fun `触摸板增益_宿主降分辨率到1216帧时仍按1920桌面宽算`() {
        // 旧实现拿帧宽算：帧 1216 / 内容 1216 × 0.5 = 0.5。桌面宽恒 1920，增益必须仍是 0.789。
        val oldFrameWidthGain = PointerMotionPlanner.gainFor(1216.0, 1216.0)
        val gain = PointerMotionPlanner.gainFor(1920.0, 1216.0)
        assertEquals("按帧宽算会掉到 0.5（复现旧口径）", 0.5, oldFrameWidthGain, 1e-9)
        assertEquals("按桌面宽算保持 0.789", 1920.0 / 1216.0 * 0.5, gain, 1e-9)
        assertTrue("降档不能把灵敏度压低", gain > oldFrameWidthGain + 0.2)
    }

    @Test
    fun `触摸板增益_裁剪帧按整块桌面在输入面里的宽换算`() {
        // 桌面 1920、这一帧只覆盖 50% 桌面（960 桌面像素）并显示在 608px 宽的内容里：
        // 整块桌面在输入面里占 608 / 0.5 = 1216px → 增益与整帧完全一致。
        val visibleDesktopWidth = 608.0 / 0.5
        val gain = PointerMotionPlanner.gainFor(1920.0, visibleDesktopWidth)
        assertEquals(1920.0 / 1216.0 * 0.5, gain, 1e-9)
    }

    @Test
    fun `触摸板增益_放大后同距离手指走更少远端像素`() {
        val base = PointerMotionPlanner.gainFor(1920.0, 1216.0)
        val zoomed = PointerMotionPlanner.gainFor(1920.0, 1216.0 * 2.0)
        assertEquals("2x 放大后增益必须减半（放大即减速）", base / 2.0, zoomed, 1e-9)
    }

    @Test
    fun `触摸板增益_几何未知或非法时退回默认增益`() {
        for ((desktop, visible) in listOf(
            0.0 to 1216.0,
            1920.0 to 0.0,
            -1.0 to 1216.0,
            Double.NaN to 1216.0,
            1920.0 to Double.POSITIVE_INFINITY,
        )) {
            assertEquals(
                "desktop=$desktop visible=$visible 必须退回 DEFAULT_GAIN",
                PointerMotionPlanner.DEFAULT_GAIN,
                PointerMotionPlanner.gainFor(desktop, visible),
                0.0,
            )
        }
    }

    @Test
    fun `触摸板增益_夹在上下限内`() {
        assertEquals(
            "极小可见宽不能把增益抬过上限",
            PointerMotionPlanner.MAX_GAIN,
            PointerMotionPlanner.gainFor(100000.0, 1.0),
            0.0,
        )
        assertEquals(
            "极大可见宽不能把增益压到下限以下",
            PointerMotionPlanner.MIN_GAIN,
            PointerMotionPlanner.gainFor(10.0, 100000.0),
            0.0,
        )
    }

    // 单指该驱动光标还是平移视口，不再是一个独立的策略对象：**单指永远是光标**，
    // 平移视口并入双指手势，判定表在 TouchGestureTrackerTest 里按手指数 × 缩放态钉住
    // （`singleFinger_whenZoomed_stillDrivesCursor` / `twoFingerDrag_whenZoomed_pansViewport…`）。
}
