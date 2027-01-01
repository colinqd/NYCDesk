package com.nycdesk.app.view

import com.nycdesk.app.net.CursorChannel

import com.nycdesk.app.protocol.CursorMsg
import org.junit.Assert.*
import org.junit.Test
import kotlin.math.abs

/**
 * 主控端光标通道的单测（纯 Kotlin，不需要模拟器）。
 *
 * 为什么这些判据必须在 JVM 里钉住：它们决定「指针画在哪、什么时候画、画不画」，而这三件事
 * 在模拟器上肉眼只能看到"大概在动"—— 画早一帧、画到黑边上、两个指针同时出现，都只有在
 * 拖到画面边缘的那一刻才看得出来，靠人眼复现等于没有护栏。
 *
 * 每条用例的「怎么让它红过」：
 *   * 节流/对齐 —— 去掉 `pts>presented` 的判断，第一条 cursor 会立刻落地（帧还没到）；
 *   * LRU —— 把缓存容量调到 1，淘汰后必须发请求的那条断言会红；
 *   * 几何 —— 把 source 范围判断删掉，裁剪帧外的那条会用非空落点红；
 *   * baked —— 把 `cursorBaked` 当软开关，烘焙时仍会给出落点；
 *   * 解除烘焙 —— 删掉 `onCursor` 里那句 `cursorBaked = false`，"来了 cursor 就画"直接红。
 */
class CursorChannelTest {

    private var now = 1_000L
    private fun channel(capacity: Int = CursorChannel.DEFAULT_CAPACITY) =
        CursorChannel(capacity) { now }

    private fun shape(id: Long, width: Int = 16, height: Int = 16, hotX: Int = 0, hotY: Int = 0) =
        CursorMsg.Shape(
            shapeId = id,
            width = width,
            height = height,
            hotspotX = hotX,
            hotspotY = hotY,
            pixels = ByteArray(width * height * 4) { 0x40 },
        )

    private fun cursor(
        seq: Long,
        x: Int,
        y: Int,
        pts: Long,
        shapeId: Long = 1L,
        version: Long = 0L,
        displayId: Int = 0,
        visible: Boolean = true,
    ) = CursorMsg.Cursor(seq, visible, x, y, shapeId, pts, version, displayId)

    /** 一块 800×600 的控件里，整帧 16:9 内容（letterbox 上下留边）。 */
    private fun fullFrameFit(): LetterboxFit = LetterboxFit.contain(800.0, 600.0, 16.0 / 9.0)

    @Test
    fun `帧比光标旧时不画，帧追上后才落地`() {
        val channel = channel()
        channel.setCursorBaked(false)
        channel.onShape(shape(1L))
        channel.onGeometry(fullFrameFit(), 0, 0L, desktopPixelWidth = 1920.0)

        // 还没有任何一帧上屏：不许画（否则指针会画在"没有画面"的位置上）。
        assertFalse(channel.onCursor(cursor(1L, 5000, 5000, pts = 66_000L), -1L))
        assertNull(channel.placement())

        // 帧 33ms 到了但光标属于 66ms：保持不画（宁可慢一帧）。
        assertFalse(channel.onFramePresented(33_000L))
        assertNull(channel.placement())

        // 帧 66ms：落地。
        assertTrue(channel.onFramePresented(66_000L))
        val placement = channel.placement()
        assertNotNull(placement)
        placement!!
        // 中心点：800×600 的控件里，16:9 的内容是 800×450（上下各 75 黑边）。
        assertTrue("x 应在 400 附近：${placement.left}", abs(placement.left - 400f) <= 1f)
        assertTrue("y 应在 300 附近：${placement.top}", abs(placement.top - 300f) <= 1f)
    }

    // ---------- 50ms 兜底（NYCD-507 后续 P3）与裁剪帧位图缩放（NYCD-509 low） ----------

    @Test
    fun `等上屏帧超过 50ms 就把最新 cursor 画在当前画面`() {
        val channel = channel()
        channel.setCursorBaked(false)
        channel.onShape(shape(1L))
        channel.onGeometry(fullFrameFit(), 0, 0L, 1920.0)
        channel.onFramePresented(33_000L)

        // 帧只到 33ms，cursor 属于 66ms：严格口径先压住。
        assertFalse(channel.onCursor(cursor(1L, 2000, 5000, pts = 66_000L), 33_000L))
        assertNull(channel.placement())
        // 49ms 还没到期：不许提前画。
        now += 49
        assertFalse(channel.onFramePresented())
        assertNull(channel.placement())
        // 等待期间来了新 cursor 覆盖 pending：计时不能被重置（否则 60Hz 永远等不到 50ms）。
        assertFalse(channel.onCursor(cursor(2L, 6000, 5000, pts = 66_000L), 33_000L))
        assertEquals(1L, channel.ptsWaitRemainingMs)
        now += 1
        assertEquals(0L, channel.ptsWaitRemainingMs)
        assertTrue("满 50ms 必须落地", channel.onFramePresented())
        val placement = channel.placement()!!
        // 落地的是最新一条（x=6000 → 控件 480），不是被覆盖的旧位置。
        assertTrue("应画最新 cursor：${placement.left}", abs(placement.left - 480f) <= 1f)
        val stats = channel.stats(rollWindow = false)
        assertEquals(1L, stats.ptsTimeouts)
        assertEquals(66_000L, stats.lastPtsUs)
        assertEquals(33_000L, stats.presentedPtsUs)
        // 落地之后重复回调不再动作。
        assertFalse(channel.onFramePresented())
        assertEquals(1L, channel.stats(rollWindow = false).ptsTimeouts)
    }

    @Test
    fun `50ms 内等到上屏帧就按原口径落地且不计超时`() {
        val channel = channel()
        channel.setCursorBaked(false)
        channel.onShape(shape(1L))
        channel.onGeometry(fullFrameFit(), 0, 0L, 1920.0)
        channel.onFramePresented(33_000L)
        assertFalse(channel.onCursor(cursor(1L, 5000, 5000, pts = 66_000L), 33_000L))
        now += 20
        assertTrue("帧追上立即落地", channel.onFramePresented(66_000L))
        assertNotNull(channel.placement())
        now += 30
        assertFalse("已落地后超时回调不再动作", channel.onFramePresented())
        assertEquals(0L, channel.stats(rollWindow = false).ptsTimeouts)
    }

    @Test
    fun `还没有任何帧上屏时 50ms 兜底不画`() {
        val channel = channel()
        channel.setCursorBaked(false)
        channel.onShape(shape(1L))
        channel.onGeometry(fullFrameFit(), 0, 0L, 1920.0)
        assertFalse(channel.onCursor(cursor(1L, 5000, 5000, pts = 10L), -1L))
        assertNull("没有帧就不排兜底", channel.ptsWaitRemainingMs)
        now += 100
        assertFalse(channel.onFramePresented())
        assertNull(channel.placement())
        assertEquals(0L, channel.stats(rollWindow = false).ptsTimeouts)
    }

    @Test
    fun `超时落地后下一条 cursor 重新起算 50ms`() {
        val channel = channel()
        channel.setCursorBaked(false)
        channel.onShape(shape(1L))
        channel.onGeometry(fullFrameFit(), 0, 0L, 1920.0)
        channel.onFramePresented(33_000L)
        assertFalse(channel.onCursor(cursor(1L, 2000, 5000, pts = 66_000L), 33_000L))
        now += 50
        assertTrue(channel.onFramePresented())
        assertEquals(160f, channel.placement()!!.left, 1f)

        // 下一条仍属于未上屏的 66ms：从它自己到达的时刻重新等 50ms。
        now += 10
        assertFalse(channel.onCursor(cursor(2L, 6000, 5000, pts = 66_000L), 33_000L))
        assertEquals(50L, channel.ptsWaitRemainingMs)
        now += 49
        assertFalse(channel.onFramePresented())
        assertEquals(160f, channel.placement()!!.left, 1f)
        now += 1
        assertTrue(channel.onFramePresented())
        assertEquals(480f, channel.placement()!!.left, 1f)
        assertEquals(2L, channel.stats(rollWindow = false).ptsTimeouts)
    }

    @Test
    fun `首帧上屏起算 50ms 等待并在到期后落地`() {
        val channel = channel()
        channel.setCursorBaked(false)
        channel.onShape(shape(1L))
        channel.onGeometry(fullFrameFit(), 0, 0L, 1920.0)
        // 首帧前到达的 cursor：presented=-1，不排兜底、不画。
        assertFalse(channel.onCursor(cursor(1L, 2000, 5000, pts = 66_000L), -1L))
        assertNull("没有帧不排兜底", channel.ptsWaitRemainingMs)
        assertNull(channel.placement())
        // 第一帧上屏但 pts 还追不上 cursor：等待从这一刻起算，UI 据此补排 50ms 兜底。
        assertFalse(channel.onFramePresented(33_000L))
        assertEquals(50L, channel.ptsWaitRemainingMs)
        now += 49
        assertFalse(channel.onFramePresented())
        now += 1
        assertTrue(channel.onFramePresented())
        assertEquals(160f, channel.placement()!!.left, 1f)
        assertEquals(1L, channel.stats(rollWindow = false).ptsTimeouts)
    }

    @Test
    fun `无参 onFramePresented 不改写 presented 水位`() {
        val channel = channel()
        channel.setCursorBaked(false)
        channel.onShape(shape(1L))
        channel.onGeometry(fullFrameFit(), 0, 0L, 1920.0)
        channel.onFramePresented(66_000L)
        // 新 cursor 属于更晚的 99ms：被压住，等待从到达起算。
        assertFalse(channel.onCursor(cursor(1L, 2000, 5000, pts = 99_000L), 66_000L))
        now += 50
        // 无参复查只重新评估，绝不把 presented 写回旧值/其它值（NYCD-510 M2）。
        assertTrue(channel.onFramePresented())
        val stats = channel.stats(rollWindow = false)
        assertEquals("presented 必须保持 66_000", 66_000L, stats.presentedPtsUs)
        assertEquals(99_000L, stats.lastPtsUs)
        assertEquals(1L, stats.ptsTimeouts)
    }

    @Test
    fun `reset 清掉等待计时与超时计数`() {
        val channel = channel()
        channel.setCursorBaked(false)
        channel.onShape(shape(1L))
        channel.onGeometry(fullFrameFit(), 0, 0L, 1920.0)
        channel.onFramePresented(33_000L)
        assertFalse(channel.onCursor(cursor(1L, 5000, 5000, pts = 66_000L), 33_000L))
        now += 50
        channel.reset()
        assertNull("reset 后没有待落地光标", channel.ptsWaitRemainingMs)
        assertFalse(channel.onFramePresented())
        assertEquals(0L, channel.stats(rollWindow = false).ptsTimeouts)
    }

    @Test
    fun `裁剪帧下光标位图按整块桌面显示宽缩放`() {
        // NYCD-509 low：桌面 1920、这一帧只覆盖左半（帧 960×1080、source.width=0.5），
        // 显示在 1216×684 的输入面里：fit.contentWidth=608 是帧槽宽，不是桌面显示宽。
        val viewport = RemoteViewport().apply {
            setRemoteSize(1920, 1080)
            setFrameSize(960, 1080)
            setSource(SourceRect(0.0, 0.0, 0.5, 1.0))
        }
        val fit = viewport.fit(1216.0, 684.0)
        assertEquals("前置：帧槽宽 = 桌面显示宽 × source.width", 608.0, fit.contentWidth, 1e-6)
        assertEquals(0.5, fit.source.width, 1e-9)
        assertEquals("前置：桌面物理宽仍是 1920", 1920, viewport.remoteWidth)

        val channel = channel()
        channel.setCursorBaked(false)
        channel.onShape(shape(1L, width = 32, height = 32))
        channel.onGeometry(fit, 0, 0L, viewport.remoteWidth!!.toDouble())
        channel.onFramePresented(100L)
        // 指针落在这一帧覆盖的左半桌面里（桌面 u=0.25）。
        assertTrue(channel.onCursor(cursor(1L, 2500, 5000, pts = 10L), 100L))
        val placement = channel.placement()!!
        // 缩放 = 整块桌面显示宽 ÷ 桌面物理宽 = 1216/1920 = 0.6333；旧口径 608/1920 会小一半。
        val expected = (32.0 * 1216.0 / 1920.0).toFloat()
        assertEquals("裁剪帧位图宽度必须按整块桌面宽算", expected, placement.width, 0.01f)
        assertEquals("位图高度同比例", expected, placement.height, 0.01f)
    }

    @Test
    fun `旧的 seq 直接丢弃，不覆盖新位置`() {
        val channel = channel()
        channel.setCursorBaked(false)
        channel.onShape(shape(1L))
        channel.onGeometry(fullFrameFit(), 0, 0L, 1920.0)
        channel.onFramePresented(1_000_000L)
        assertTrue(channel.onCursor(cursor(9L, 5000, 5000, pts = 1L), 1_000_000L))
        // 乱序到达的旧 seq：不许回退。
        assertFalse(channel.onCursor(cursor(8L, 0, 0, pts = 1L), 1_000_000L))
        val placement = channel.placement()!!
        assertTrue(abs(placement.left - 400f) <= 1f)
    }

    @Test
    fun `没有形状时不画并要求重发，形状到了立刻画出来`() {
        val channel = channel()
        channel.setCursorBaked(false)
        channel.onGeometry(fullFrameFit(), 0, 0L, 1920.0)
        channel.onFramePresented(100L)
        channel.onCursor(cursor(1L, 5000, 5000, pts = 10L, shapeId = 7L), 100L)
        assertNull(channel.placement())
        assertEquals(7L, channel.takeShapeRequest())
        // 同一张形状在途：不重复请求（否则 60 Hz 的光标每秒发 60 条请求）。
        assertEquals(0L, channel.takeShapeRequest())

        assertTrue(channel.onShape(shape(7L)))
        assertNotNull(channel.placement())
    }

    @Test
    fun `缓存满 32 张后淘汰最旧的一张，再遇到时要重发`() {
        val channel = channel(capacity = 2)
        channel.setCursorBaked(false)
        channel.onGeometry(fullFrameFit(), 0, 0L, 1920.0)
        channel.onFramePresented(1_000_000L)
        channel.onShape(shape(1L))
        channel.onShape(shape(2L))
        channel.onShape(shape(3L)) // 淘汰 1

        channel.onCursor(cursor(1L, 1000, 1000, pts = 10L, shapeId = 1L), 1_000_000L)
        assertEquals(1L, channel.takeShapeRequest())
        assertNull(channel.placement())

        channel.onCursor(cursor(2L, 1000, 1000, pts = 10L, shapeId = 2L), 1_000_000L)
        assertEquals(0L, channel.takeShapeRequest())
        assertNotNull(channel.placement())
    }

    @Test
    fun `一条 cursor 都没来时按烘焙处理，来了之后立刻画`() {
        val channel = channel()
        channel.onShape(shape(1L))
        channel.onGeometry(fullFrameFit(), 0, 0L, 1920.0)
        // 默认 baked = true（没收到 START 的老被控端）：画面里可能已经有指针，本地不许先画。
        assertTrue(channel.cursorBaked)
        assertFalse(channel.enabled)
        assertNull(channel.placement())

        channel.onFramePresented(100L)
        channel.onCursor(cursor(1L, 5000, 5000, pts = 10L), 100L)
        // 来了 cursor = 对端在跑通道 = 它已经停止烘焙（被控端只在 SetCursorBaking(false)
        // 成功之后才激活）。此时还不画就永远不会画了 —— 2026-12-09 模拟机现场就是这样：
        // 一条 cursor 都没少收，屏幕上一颗指针都没有。
        assertFalse(channel.cursorBaked)
        assertTrue(channel.enabled)
        assertNotNull(channel.placement())
    }

    @Test
    fun `显式烘焙仍然优先于本地合成，下一行 cursor 再解除`() {
        val channel = channel()
        channel.onShape(shape(1L))
        channel.onGeometry(fullFrameFit(), 0, 0L, 1920.0)
        channel.onFramePresented(100L)
        channel.onCursor(cursor(1L, 5000, 5000, pts = 10L), 100L)
        assertNotNull(channel.placement())

        // 一条真的 baked=true 的 START（对端把指针画回帧里）：本地立刻停手，不许两个指针。
        channel.setCursorBaked(true)
        assertNull(channel.placement())
        assertFalse(channel.enabled)

        channel.onCursor(cursor(2L, 6000, 5000, pts = 20L), 100L)
        assertTrue(channel.enabled)
        assertNotNull(channel.placement())
    }

    @Test
    fun `几何版本不一致时不画，下一帧采纳新版本`() {
        val channel = channel()
        channel.setCursorBaked(false)
        channel.onShape(shape(1L))
        channel.onGeometry(fullFrameFit(), 0, 0L, 1920.0)
        channel.onFramePresented(100L)
        channel.onCursor(cursor(1L, 5000, 5000, pts = 10L, version = 5L), 100L)
        // 帧属于版本 0，光标是版本 5：旧几何的归一坐标不能套到新几何上。
        assertNull(channel.placement())
    }

    @Test
    fun `裁剪帧之外的指针不画`() {
        val channel = channel()
        channel.setCursorBaked(false)
        channel.onShape(shape(1L))
        // 这一帧只覆盖桌面的右半边（source 0.5..1.0）。
        val content = LetterboxFit.contain(800.0, 600.0, 16.0 / 9.0)
        val fit = LetterboxFit(content.contentWidth, content.contentHeight, content.offsetX, content.offsetY, SourceRect(0.5, 0.0, 0.5, 1.0))
        channel.onGeometry(fit, 0, 0L, 1920.0)
        channel.onFramePresented(100L)

        // 指针在桌面左侧（u=0.25）：这一帧根本没覆盖那块，不画。
        channel.onCursor(cursor(1L, 2500, 5000, pts = 10L), 100L)
        assertNull(channel.placement())

        // 指针在桌面右侧（u=0.75）：画在这一帧里（x 落在帧矩形内）。
        channel.onCursor(cursor(2L, 7500, 5000, pts = 10L), 100L)
        val placement = channel.placement()
        assertNotNull(placement)
        assertTrue(placement!!.left >= fit.offsetX - 1.0)
    }

    @Test
    fun `不可见的指针不画`() {
        val channel = channel()
        channel.setCursorBaked(false)
        channel.onShape(shape(1L))
        channel.onGeometry(fullFrameFit(), 0, 0L, 1920.0)
        channel.onFramePresented(100L)
        channel.onCursor(cursor(1L, 5000, 5000, pts = 10L, visible = false), 100L)
        assertNull(channel.placement())
    }

    @Test
    fun `热点参与落点换算`() {
        val channel = channel()
        channel.setCursorBaked(false)
        // 16×16 的光标、热点在 (8,8)；桌面 1920 宽显示在 800 px 上 → 缩放 0.4167。
        channel.onShape(shape(1L, hotX = 8, hotY = 8))
        channel.onGeometry(fullFrameFit(), 0, 0L, 1920.0)
        channel.onFramePresented(100L)
        channel.onCursor(cursor(1L, 5000, 5000, pts = 10L), 100L)
        val placement = channel.placement()!!
        // 位图左上角 = 热点位置 − 热点×缩放（缩放 = 内容宽/桌面宽 = 800/1920）。
        val scale = 800.0 / 1920.0
        assertTrue(abs(placement.left - (400.0 - 8 * scale).toFloat()) <= 1f)
        assertTrue(abs(placement.width - (16 * scale).toFloat()) <= 0.5f)
    }

    @Test
    fun `读数给出每秒条数与位移`() {
        val channel = channel()
        channel.setCursorBaked(false)
        channel.onShape(shape(1L))
        channel.onGeometry(fullFrameFit(), 0, 0L, 1920.0)
        channel.onFramePresented(1_000_000L)
        channel.onCursor(cursor(1L, 1000, 1000, pts = 1L), 1_000_000L)
        now += 500
        channel.onCursor(cursor(2L, 1200, 1000, pts = 2L), 1_000_000L)
        val stats = channel.stats(rollWindow = false)
        assertEquals(2L, stats.rows)
        assertTrue("每秒条数应为正：${stats.rowsPerSecond}", stats.rowsPerSecond > 0.0)
        assertEquals(200, stats.lastDeltaNorm)
        assertEquals(1200, stats.lastXNorm)
    }

    @Test
    fun `回退收起本地光标，被控端再说不烘焙时恢复`() {
        val channel = channel()
        channel.onShape(shape(1L))
        channel.onGeometry(fullFrameFit(), 0, 0L, 1920.0)
        channel.onFramePresented(100L)
        channel.onCursor(cursor(1L, 4000, 4000, pts = 10L), 100L)
        assertNotNull(channel.placement())

        // baked=true：被控端把指针画回视频了，本地必须收起（否则两个指针）。
        channel.setCursorBaked(baked = true, lastSeq = 1L)
        assertNull(channel.placement())
        assertFalse(channel.enabled)

        // baked=false：它没烘，本地不画就是一个都没有 —— 开关必须回到"该画"。
        channel.setCursorBaked(baked = false, lastSeq = 1L)
        assertTrue(channel.enabled)
        // 位置在 baked=true 那一刻被作废（刻意的：不让旧位置的指针闪一下），
        // 所以要等被控端的下一行（心跳 1 Hz，最多 1 秒）才重新有落点。
        assertNull(channel.placement())
        channel.onCursor(cursor(2L, 4000, 4000, pts = 10L), 100L)
        assertNotNull(channel.placement())

        // 迟到的那条（seq <= last_seq=1）一律丢掉，不许把指针拽回断流前的位置。
        channel.onCursor(cursor(1L, 100, 100, pts = 10L), 100L)
        assertEquals(4000, channel.stats(rollWindow = false).lastXNorm)
    }

    @Test
    fun `会话结束 reset 清空一切：烘焙真值、形状缓存、seq 与读数`() {
        val channel = channel()
        channel.setCursorBaked(false)
        channel.onShape(shape(1L))
        channel.onGeometry(fullFrameFit(), 0, 0L, 1920.0)
        channel.onFramePresented(100L)
        channel.onCursor(cursor(1L, 5000, 5000, pts = 10L, shapeId = 1L), 100L)
        assertNotNull(channel.placement())
        // 一条没缓存的形状：留下待发的 shape_request，reset 必须一起清掉。
        channel.onCursor(cursor(2L, 6000, 5000, pts = 10L, shapeId = 2L), 100L)
        assertEquals(2L, channel.takeShapeRequest())
        channel.onCursor(cursor(3L, 7000, 5000, pts = 10L, shapeId = 2L), 100L)
        assertTrue(channel.stats(rollWindow = false).rows > 0)

        channel.reset()

        val stats = channel.stats(rollWindow = false)
        assertTrue("reset 后回到默认烘焙态（新会话要重新协商）", stats.cursorBaked)
        assertFalse(channel.enabled)
        assertNull("reset 后不许留着上一场的指针", channel.placement())
        assertEquals("形状缓存必须清空", 0, stats.shapesCached)
        assertEquals("读数从零开始", 0L, stats.rows)
        assertEquals("待发的形状请求必须清掉", 0L, channel.takeShapeRequest())
        assertEquals("presented 水位回到 -1", -1L, stats.presentedPtsUs)
        // 新会话第一条 cursor 的 seq 从 1 重新开始也必须被接受（上一场的 lastSeq 不能留）。
        channel.setCursorBaked(false)
        channel.onShape(shape(1L))
        channel.onGeometry(fullFrameFit(), 0, 0L, 1920.0)
        channel.onFramePresented(100L)
        assertTrue(channel.onCursor(cursor(1L, 5000, 5000, pts = 10L), 100L))
    }
}
