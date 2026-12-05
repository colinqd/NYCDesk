package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import kotlin.math.abs
import kotlin.math.roundToInt

/**
 * 画面几何必须是**纯函数**且**只能等比**（NYCD-149）。
 *
 * 现场（2026-12-05，Android 主控经中继连家里 Windows，5G）：被控端发 1216×738（16:9），
 * 主控端渲染区 908×932，读数 `画面 1216×738 · 缩放 2.1x · 已偏移 · 整帧 908×932 → 908×932
 * (Normal)`，Capy 窗口的字体被横向拉宽。也就是说整个帧被缩放到渲染区尺寸（908×932），
 * 宽高比从 1.648 变成 0.974 —— 横向压了 40.9%（下面「现场复现」那三条钉住的正是它）。
 *
 * 正确行为：`min(908/1216, 932/738)` 缩放并居中留黑边，**任何倍率、任何面板尺寸**下都不许非等比。
 *
 * 三条断言口径：
 *   * 尺寸要精确（908×551.07 这种），位置要精确（居中 = (932-551.07)/2 = 190.46）；
 *   * 「等比」一律用宽高比相对偏差断言，不用肉眼看；
 *   * 生产链路（`RemoteViewport` + ack）与纯函数必须给出同一个矩形，否则本文件只是
 *     另写了一份理想实现 —— 那正是 CREW 里「夹具与实现错在同一个假设上」会出现假绿的地方。
 */
class VideoGeometryTest {

    /** 渲染矩形相对帧像素宽高比的偏差（0 = 等比）。 */
    private fun drift(rect: RenderRect, frameWidth: Int, frameHeight: Int): Double {
        val want = frameWidth.toDouble() / frameHeight
        return abs(rect.width / rect.height - want) / want
    }

    private fun drift(rect: LetterboxFit, frameWidth: Int, frameHeight: Int): Double {
        val want = frameWidth.toDouble() / frameHeight
        return abs(rect.contentWidth / rect.contentHeight - want) / want
    }

    // ---------- 1. 现场那一组数字 ----------

    @Test
    fun `1216x738 的帧放进 908x932 的渲染区：908x551、上下各 190_5 黑边`() {
        val rect = VideoGeometry.fit(1216, 738, 908.0, 932.0, scale = 1.0)
        assertEquals(908.0, rect.width, 1e-9)
        assertEquals(908.0 * 738 / 1216, rect.height, 1e-6)
        assertEquals(551.0723684210526, rect.height, 1e-6)
        assertEquals("居中：左右不留边", 0.0, rect.left, 1e-9)
        assertEquals("居中：上下各 (932-551.07)/2", (932.0 - 908.0 * 738 / 1216) / 2.0, rect.top, 1e-6)
        assertTrue("这一帧该是有黑边（letterbox）的", rect.letterboxed)
        assertEquals(0.0, drift(rect, 1216, 738), 1e-12)
    }

    @Test
    fun `缩放 2_1x：仍等比，且偏移只沿放不下的轴移动`() {
        // 2.1x 时两个轴都溢出：两轴都可拖。
        val zoomed = VideoGeometry.fit(1216, 738, 908.0, 932.0, scale = 2.1)
        assertEquals(0.0, drift(zoomed, 1216, 738), 1e-12)
        assertEquals(908.0 * 2.1, zoomed.width, 1e-6)
        assertEquals(908.0 * 738 / 1216 * 2.1, zoomed.height, 1e-6)
        assertTrue("2.1x 下内容溢出视口（没有黑边可留）", zoomed.height > 932.0)

        // 横拖 1000px：只许横向挪，纵向一个像素都不许动（也不许改宽高）。
        val panned = VideoGeometry.fit(1216, 738, 908.0, 932.0, scale = 2.1, panX = 1000.0)
        assertEquals("横向被夹到右边界（居中位 + 余量 = 0）", 0.0, panned.left, 1e-6)
        assertEquals(zoomed.top, panned.top, 1e-9)
        assertEquals(zoomed.width, panned.width, 1e-9)
        assertEquals(zoomed.height, panned.height, 1e-9)
        assertEquals("拖动不许改比例", 0.0, drift(panned, 1216, 738), 1e-12)

        // 只放得下一轴时：那一轴的 pan 完全无效（内容恒居中，跟着手指走会让画面从手指下滑走）。
        val tall = VideoGeometry.fit(1216, 738, 400.0, 1200.0, scale = 3.0, panY = 500.0)
        assertEquals("纵向放得下 → 恒居中", (1200.0 - tall.height) / 2.0, tall.top, 1e-6)
        assertTrue("横向溢出 → 可拖", tall.width > 400.0)
        assertEquals(0.0, drift(tall, 1216, 738), 1e-12)
    }

    // ---------- 2. 各种视口 / 各种帧，一律等比 ----------

    @Test
    fun `1920x1080 在竖屏、超宽屏、方形视口里全部等比`() {
        val viewports = listOf(
            908.0 to 932.0,     // 现场那一块接近方形的渲染区
            1080.0 to 2400.0,   // 手机竖屏整块
            2400.0 to 1080.0,   // 横屏整块
            2400.0 to 800.0,    // 超宽（21:9 窗口）
            600.0 to 1200.0,    // 极窄
            1200.0 to 1200.0,   // 正方形
        )
        for ((w, h) in viewports) {
            val rect = VideoGeometry.fit(1920, 1080, w, h, scale = 1.0)
            assertEquals("视口 ${w}x$h 下画面被拉变形了", 0.0, drift(rect, 1920, 1080), 1e-12)
            assertEquals("视口 ${w}x$h：等比 = min($w/1920, $h/1080)", minOf(w / 1920.0, h / 1080.0) * 1920.0, rect.width, 1e-9)
            assertEquals(minOf(w / 1920.0, h / 1080.0) * 1080.0, rect.height, 1e-9)
        }
    }

    @Test
    fun `面板被拖高、拖矮：每一帧都等比，且画面始终居中`() {
        // 面板尺寸是连续的（用户拖分隔条）：逐像素扫一遍也不能出一帧变形。
        var height = 300.0
        while (height <= 1400.0) {
            val rect = VideoGeometry.fit(1216, 738, 908.0, height, scale = 1.0)
            assertEquals("面板高 $height 时变形了", 0.0, drift(rect, 1216, 738), 1e-12)
            assertEquals("面板高 $height 时没居中", (height - rect.height) / 2.0, rect.top, 1e-6)
            height += 7.0
        }
    }

    @Test
    fun `帧尺寸中途变化（被控端换分辨率）：几何立即按新帧重算`() {
        val viewport = RemoteViewport()
        viewport.setFrameSize(1216, 738)
        viewport.offerFrame(SourceRect.FULL, 1216, 738)
        viewport.commitOfferedFrame()
        val before = viewport.fit(908.0, 932.0)
        assertEquals(908.0 * 738 / 1216, before.contentHeight, 1e-6)

        // 换分辨率：解码器报了一帧 1920×1080，ack 还没回来。
        viewport.setFrameSize(1920, 1080)
        val after = viewport.fit(908.0, 932.0)
        assertEquals("宽度顶满", 908.0, after.contentWidth, 1e-9)
        assertEquals("高度立即按 16:9 重算", 908.0 * 1080 / 1920, after.contentHeight, 1e-6)
        assertEquals("换分辨率之后不许有旧比例的残留", 0.0, drift(after, 1920, 1080), 1e-12)

        // 换成一个奇形怪状的比例（超宽屏）：仍然只认帧。
        viewport.setFrameSize(2560, 1080)
        val ultrawide = viewport.fit(908.0, 932.0)
        assertEquals(0.0, drift(ultrawide, 2560, 1080), 1e-12)
    }

    @Test
    fun `现场复现：ack 把桌面说成 908x932，1216x738 的帧不许被拉开`() {
        val viewport = RemoteViewport()
        // 解码器报的真实帧 —— 形状的唯一事实（改前这里只能 setRemoteSize，ack 一到就被覆盖）。
        viewport.setFrameSize(1216, 738)
        // ack 的 source_* 报成 908×932 —— 与现场读数逐字一致。
        viewport.offerFrame(SourceRect.FULL, 908, 932)
        viewport.commitOfferedFrame()

        val fit = viewport.fit(908.0, 932.0)
        assertEquals("16:9 的帧在 908×932 的渲染区里必须左右顶满", 908.0, fit.contentWidth, 1e-9)
        assertEquals("高度必须是 908 × 738/1216", 908.0 * 738 / 1216, fit.contentHeight, 1e-6)
        assertEquals("上下各留 (932-551.07)/2 的黑边", (932.0 - 908.0 * 738 / 1216) / 2.0, fit.offsetY, 1e-6)
        assertEquals("画面被拉变形了", 0.0, drift(fit, 1216, 738), 1e-9)
    }

    @Test
    fun `现场复现 2_11x：放大之后仍按帧的宽高比，画面只许等比缩放`() {
        val viewport = RemoteViewport()
        viewport.setFrameSize(1216, 738)
        viewport.offerFrame(SourceRect.FULL, 908, 932)
        viewport.commitOfferedFrame()
        viewport.applyPinch(908.0, 932.0, 454.0, 466.0, 2.11)

        val fit = viewport.fit(908.0, 932.0)
        assertEquals("放大到 2.11x 之后必须仍是 16:9", 0.0, drift(fit, 1216, 738), 1e-9)
        assertTrue("2.11x 下内容该溢出视口（否则说明倍率没生效）", fit.contentHeight > 932.0)
    }

    @Test
    fun `帧尺寸未知时才信 ack 声明的桌面尺寸，帧一到立刻失效`() {
        val viewport = RemoteViewport()
        // 首帧之前没有任何关于形状的事实，只能按被控端声明的桌面尺寸摆 —— 这一条是兜底，
        // 不是口径：真正的形状要等解码器报第一个尺寸。
        viewport.offerFrame(SourceRect.FULL, 908, 932)
        viewport.commitOfferedFrame()
        assertEquals(908.0 / 932.0, viewport.aspectRatio, 1e-12)

        // 第一帧解码出来：谎报的桌面尺寸当场失效，geometry 立刻按帧的宽高比重算。
        viewport.setFrameSize(1216, 738)
        assertEquals(1216.0 / 738.0, viewport.aspectRatio, 1e-12)
        assertEquals(0.0, drift(viewport.fit(908.0, 932.0), 1216, 738), 1e-9)
        assertEquals(1216, viewport.remoteWidth)
    }

    // ---------- 3. 生产链路：ack 说什么都不许改形状 ----------

    @Test
    fun `ack 把桌面说成渲染区尺寸时，生产链路给的就是纯函数的矩形`() {
        val viewport = RemoteViewport()
        viewport.setFrameSize(1216, 738)
        viewport.offerFrame(SourceRect.FULL, 908, 932)
        viewport.commitOfferedFrame()
        val produced = viewport.fit(908.0, 932.0)
        val pure = VideoGeometry.fit(1216, 738, 908.0, 932.0)
        assertEquals(pure.width, produced.contentWidth, 1e-9)
        assertEquals(pure.height, produced.contentHeight, 1e-9)
        assertEquals(pure.left, produced.offsetX, 1e-9)
        assertEquals(pure.top, produced.offsetY, 1e-6)
        assertEquals("口令式的对照：桌面宽高比必须回到帧的宽高比", 1216.0 / 738, viewport.aspectRatio, 1e-12)
    }

    @Test
    fun `裁剪帧回来之后：槽位按帧收敛，不按 ack 声明的桌面`() {
        val viewport = RemoteViewport()
        viewport.setFrameSize(960, 1080)      // 2x 放大后裁回来的那一块（0.89 的比例）
        viewport.offerFrame(SourceRect.fromCrop(1920, 1080, 404, 0, 960, 1080), 1920, 1080)
        viewport.commitOfferedFrame()
        assertEquals("桌面宽高比 = 帧宽高比 ÷ 裁剪窗口宽高比", 16.0 / 9.0, viewport.aspectRatio, 1e-9)
        assertEquals("桌面宽度同样由帧反推", 1920, viewport.remoteWidth)

        // ack 若把桌面说成另一对数（例如把交付尺寸当桌面，NYCD-151 之前宿主就这么报）：
        // 桌面比例**改口径**（NYCD-152）—— 裁剪帧的桌面宽高比取 ack 的声明，因为
        // `帧 ÷ 裁剪窗口` 把两条独立消息的误差乘在一起（现场 796 vs 906 → 桌面 1.56）。
        // 但 149 那条底线一条不少：**画面形状仍然只来自帧**（drift = 0），并且这条不一致
        // 必须能被算成一个数（cropDrift ≠ 0），而不是静默消失。
        val liar = RemoteViewport()
        liar.setFrameSize(960, 1080)
        liar.offerFrame(SourceRect.fromCrop(1920, 1080, 404, 0, 960, 1080), 960, 1080)
        liar.commitOfferedFrame()
        assertEquals("裁剪帧的桌面比例取声明", 960.0 / 1080.0, liar.aspectRatio, 1e-9)
        val rect = liar.fit(908.0, 932.0)
        assertEquals("谎报的桌面尺寸不许改画面形状", 0.0, drift(rect, 960, 1080), 1e-9)
        assertTrue(
            "帧与声明对不上这件事必须能被算出来",
            VideoGeometry.cropDrift(960, 1080, liar.source, liar.aspectRatio) > 1e-3,
        )
    }

    @Test
    fun `首帧之前没有帧尺寸：退回 16_9 兜底，不上报非等比`() {
        val viewport = RemoteViewport()
        val rect = viewport.fit(908.0, 932.0)
        assertEquals("16:9 兜底", 908.0 * 9 / 16, rect.contentHeight, 1e-9)
        assertTrue("没有真实帧时不给等比结论", VideoGeometry.aspectDrift(rect, null, null).isNaN())
        // 兜底比例与真实帧不符（1216×738 是 1.648，不是 1.778）时，读数必须把这件事写出来：
        // 形状此刻是猜的，用户不该被告诉「等比」。
        assertTrue(
            "兜底比例与真实帧不符时必须能被读数看见",
            VideoGeometry.aspectDrift(rect, 1216, 738) > 1e-3,
        )
        assertTrue(VideoGeometry.aspectDrift(rect, 1280, 1024) > 1e-3)
    }

    @Test
    fun `退化输入不许塌成 0、不许 NaN`() {
        val zero = VideoGeometry.fit(0, 0, 0.0, 0.0)
        assertTrue("零尺寸视口不该有渲染矩形", zero.isEmpty)

        val badFrame = VideoGeometry.fit(-1, 0, 900.0, 600.0)
        assertEquals("坏帧尺寸退回 16:9（黑边宽窄可以猜，形状不能）", 900.0, badFrame.width, 1e-9)
        assertEquals(900.0 * 9 / 16, badFrame.height, 1e-9)

        val badScale = VideoGeometry.fit(1216, 738, 908.0, 932.0, scale = Double.NaN, panX = Double.NaN)
        assertEquals("坏倍率当 1x", 908.0, badScale.width, 1e-9)
        assertEquals((932.0 - 908.0 * 738 / 1216) / 2.0, badScale.top, 1e-6)
    }

    // ---------- 5. 读数那一段（真机验收唯一能读到的证据） ----------

    @Test
    fun `读数写明渲染矩形与等比：现场那一帧是 908x551，并点名谎报的 ack`() {
        val viewport = RemoteViewport()
        viewport.setFrameSize(1216, 738)
        viewport.offerFrame(SourceRect.FULL, 908, 932)
        viewport.commitOfferedFrame()
        val text = renderSummaryText(
            fit = viewport.fit(908.0, 932.0),
            viewportWidth = 908.0,
            viewportHeight = 932.0,
            frameWidth = 1216,
            frameHeight = 738,
            ackDesktopWidth = 908,
            ackDesktopHeight = 932,
            derivedDesktopWidth = viewport.remoteWidth,
            sourceIsFull = true,
        )
        assertEquals("绘 908×551 等比 上下黑边 · ack桌面 908×932 ≠ 1216", text)
    }

    @Test
    fun `读数在放大态说裁切、在没有真实帧时不下等比结论`() {
        val zoomed = RemoteViewport()
        zoomed.setFrameSize(1216, 738)
        zoomed.offerFrame(SourceRect.FULL, 1216, 738)
        zoomed.commitOfferedFrame()
        zoomed.applyPinch(908.0, 932.0, 454.0, 466.0, 2.11)
        val zoomedText = renderSummaryText(
            fit = zoomed.fit(908.0, 932.0),
            viewportWidth = 908.0,
            viewportHeight = 932.0,
            frameWidth = 1216,
            frameHeight = 738,
            ackDesktopWidth = 1216,
            ackDesktopHeight = 738,
            derivedDesktopWidth = zoomed.remoteWidth,
            sourceIsFull = true,
        )
        assertEquals("绘 1916×1163 等比 裁切", zoomedText)

        // 首帧之前：形状只是 16:9 兜底，写「等比」等于报假，所以这一栏只有矩形与黑边。
        val empty = RemoteViewport()
        val emptyText = renderSummaryText(
            fit = empty.fit(908.0, 932.0),
            viewportWidth = 908.0,
            viewportHeight = 932.0,
            frameWidth = null,
            frameHeight = null,
            ackDesktopWidth = null,
            ackDesktopHeight = null,
            derivedDesktopWidth = null,
            sourceIsFull = true,
        )
        assertEquals("绘 908×511 上下黑边", emptyText)
    }

    // ---------- 4. 出口钳制（frameRect）：任何输入都不变形 ----------

    @Test
    fun `frameRect 出口：槽位与帧的宽高比不符时按帧重摆`() {
        // 桌面矩形 908×932（谎报），source 整帧，帧 1216×738 → 必须收敛到 908×551 居中。
        val liar = LetterboxFit(908.0, 932.0, 0.0, 0.0)
        val fixed = VideoGeometry.frameRect(liar, SourceRect.FULL, 1216, 738)
        assertEquals(908.0, fixed.contentWidth, 1e-9)
        assertEquals(551.0723684210526, fixed.contentHeight, 1e-6)
        assertEquals((932.0 - 908.0 * 738 / 1216) / 2.0, fixed.offsetY, 1e-6)

        // 稳态是恒等变换：包含容忍带以内的差异（编码端偶数对齐）时一分不动。
        val honest = LetterboxFit(908.0, 551.0, 0.0, 190.5)
        val same = VideoGeometry.frameRect(honest, SourceRect.FULL, 1216, 738)
        assertEquals(honest.contentWidth, same.contentWidth, 1e-9)
        assertEquals(honest.contentHeight, same.contentHeight, 1e-9)
        assertEquals(honest.offsetY, same.offsetY, 1e-9)

        // 帧尺寸未知：不知道就不动（旧行为），但也不会崩。
        val unknown = VideoGeometry.frameRect(liar, SourceRect.FULL, null, null)
        assertEquals(liar.contentWidth, unknown.contentWidth, 1e-9)
        assertEquals(liar.contentHeight, unknown.contentHeight, 1e-9)
    }

    // ---------- 5. 图层矩形 vs 解码器写的缓冲（2026-12-05「缩放/拖动就花屏」） ----------

    @Test
    fun `缩放与拖动只改图层矩形，解码器写的那块缓冲一直是帧像素`() {
        // 现场读数：`画面 618×1080 · 缩放 0.8x · 整帧 572×1080 → 572×1080 (Normal) · 绘 947×1655`。
        // 0.8x / 1.0x / 2.1x 的图层矩形差很多（而且放大后比视口还大），但解码器写的那块缓冲
        // 必须一直是 572×1080：SurfaceView 的缓冲几何若跟着图层每帧换一次，媒体解码器就在往
        // 一块**它没有被通知过**的缓冲里写 —— 现场看到的「同一段文字在不同位置反复出现」
        // 正是这种撕裂 + 重采样的形状。
        val viewport = RemoteViewport()
        viewport.setFrameSize(572, 1080)
        viewport.offerFrame(SourceRect.FULL, 572, 1080)
        viewport.commitOfferedFrame()
        val rects = mutableListOf<LetterboxFit>()
        for (scale in listOf(0.8, 1.0, 2.1)) {
            viewport.applyPinch(618.0, 1080.0, 309.0, 540.0, scale / viewport.scale)
            val rect = viewport.fit(618.0, 1080.0)
            rects.add(rect)
            val buffer = VideoGeometry.surfaceBufferSize(
                572, 1080, rect.contentWidth.roundToInt(), rect.contentHeight.roundToInt(),
            )
            assertEquals("${scale}x 下缓冲被跟着图层尺寸改了", 572, buffer.first)
            assertEquals("${scale}x 下缓冲被跟着图层尺寸改了", 1080, buffer.second)
        }
        // 对照：图层矩形确实随倍率变了（否则上面那三条会被「什么都没变」满足）。
        assertTrue("0.8x 的图层必须比 2.1x 小，否则这条用例没在测缩放", rects[0].contentWidth < rects[2].contentWidth)
        assertTrue("0.8x 的图层必须比视口小", rects[0].contentWidth < 618.0)

        // 还没有帧的时候没有形状可说：缓冲只能跟随视图（旧行为，不崩）。
        val unknown = VideoGeometry.surfaceBufferSize(null, null, 618, 1080)
        assertEquals(618, unknown.first)
        assertEquals(1080, unknown.second)
    }

    @Test
    fun `frameRect 幂等：已经按帧摆好的矩形再钳一次一分不动`() {
        // 裁剪帧 + 谎报的桌面矩形：第一次收敛到帧宽高比，再钳一次必须逐位相同 ——
        // 不幂等就会在「每帧重新摆放」的热路径上一点点漂（拖动时表现为画面缓慢变形）。
        val once = VideoGeometry.frameRect(LetterboxFit(947.0, 1655.0, -100.0, -200.0), SourceRect.FULL, 572, 1080)
        val twice = VideoGeometry.frameRect(once, SourceRect.FULL, 572, 1080)
        assertEquals(once, twice)
        assertEquals(572.0 / 1080.0, once.contentWidth / once.contentHeight, VideoGeometry.ASPECT_TOLERANCE)
    }

    @Test
    fun `拖动只平移不改尺寸，重复读同一份几何不累积`() {
        // 2.1x 下横向拖 100px：宽度与高度一个像素都不变，只有 left 跟着走。
        val viewport = RemoteViewport()
        viewport.setFrameSize(1216, 738)
        viewport.offerFrame(SourceRect.FULL, 1216, 738)
        viewport.commitOfferedFrame()
        viewport.applyPinch(908.0, 932.0, 454.0, 466.0, 2.1)
        val before = viewport.fit(908.0, 932.0)
        viewport.applyPan(908.0, 932.0, -100.0, 0.0)
        val after = viewport.fit(908.0, 932.0)
        assertEquals(before.contentWidth, after.contentWidth, 1e-9)
        assertEquals(before.contentHeight, after.contentHeight, 1e-9)
        assertEquals(before.offsetX - 100.0, after.offsetX, 1e-9)
        assertEquals(before.offsetY, after.offsetY, 1e-9)
        // 纯函数：同一份几何连读两次逐位相同（没有随机/累积状态）。
        assertEquals(after, viewport.fit(908.0, 932.0))
    }

    @Test
    fun `任何倍率与面板尺寸下，生产链路的渲染矩形都不变形`() {
        val frames = listOf(1216 to 738, 1920 to 1080, 1280 to 1024, 2560 to 1080)
        val boxes = listOf(908.0 to 932.0, 1080.0 to 2400.0, 2000.0 to 700.0)
        val scales = listOf(0.5, 1.0, 1.37, 2.11, 4.0)
        for ((fw, fh) in frames) {
            for ((bw, bh) in boxes) {
                for (scale in scales) {
                    val viewport = RemoteViewport()
                    viewport.setFrameSize(fw, fh)
                    viewport.offerFrame(SourceRect.FULL, fw, fh)
                    viewport.commitOfferedFrame()
                    viewport.applyPinch(bw, bh, bw / 2, bh / 2, scale)
                    val rect = viewport.fit(bw, bh)
                    assertEquals(
                        "帧 ${fw}x$fh / 视口 ${bw}x$bh / ${scale}x 下变形了",
                        0.0, drift(rect, fw, fh), VideoGeometry.ASPECT_TOLERANCE,
                    )
                    assertEquals(0.0, VideoGeometry.aspectDrift(rect, fw, fh), VideoGeometry.ASPECT_TOLERANCE)
                }
            }
        }
    }
    // ---------- 4. 第三次复报：矩形与事实互相证明（NYCD-152） ----------

    /**
     * 任务书给的精确值：906×1080 的帧、1080×2400 的视口、1.5 倍。
     *
     * 这条是"几何能不能自我证明"的基准 —— 数字全部手算得出，任何一处宽高来源串了都会红：
     * contain = min(1080/906, 2400/1080) = 1.192…（宽顶满），内容 1080×1287.417，
     * ×1.5 = 1620×1931.126，横向居中 (-270)、纵向 (2400−1931.126)/2 = 234.437。
     */
    @Test
    fun `906x1080 帧在 1080x2400 视口 1_5 倍的矩形是精确值`() {
        val rect = VideoGeometry.fit(906, 1080, 1080.0, 2400.0, scale = 1.5)
        val wantWidth = 1620.0
        val wantHeight = 1620.0 * 1080.0 / 906.0
        assertEquals(wantWidth, rect.width, 1e-9)
        assertEquals(wantHeight, rect.height, 1e-9)
        assertEquals(-270.0, rect.left, 1e-9)
        assertEquals((2400.0 - wantHeight) / 2.0, rect.top, 1e-9)
        assertEquals(0.0, drift(rect, 906, 1080), VideoGeometry.ASPECT_EPSILON)
    }

    /**
     * 现场那个矩形（853×1157，宽高比 0.7372）**不是** 906×1080 这一帧该有的形状。
     *
     * 这是第三次复报的核心：读数写着 `绘 853×1157 等比`，而"等比"比的是**帧**（796×1080），
     * 不是 ack 说这一帧覆盖的那块桌面（906×1080）。自查必须把这种矩形判成不成立，并按帧锁形。
     */
    @Test
    fun `现场矩形 853x1157 对 906x1080 的帧判不成立且锁回帧形`() {
        val field = RenderRect(left = 557.0, top = 0.0, width = 853.0, height = 1157.0, letterboxed = false)
        val audit = VideoGeometry.audit(
            computed = field,
            applied = field,
            frameWidth = 906,
            frameHeight = 1080,
            viewportWidth = 1205.0,
            viewportHeight = 2400.0,
            scale = 1.5,
            usedDesktopAspect = 16.0 / 9.0,
            ackDesktopAspect = 16.0 / 9.0,
            source = SourceRect(0.3078, 0.0, 0.4719, 1.0),
        )
        assertTrue("13.8% 的宽高比偏差必须被判不成立", !audit.ok)
        assertEquals("aspect", audit.reason)
        val locked = VideoGeometry.frameLocked(field, 906, 1080)
        assertEquals("锁形之后必须与帧等比", 0.0, drift(locked, 906, 1080), VideoGeometry.ASPECT_EPSILON)
        // 锁形只许缩多出来的那一轴：这一帧按 853 宽应该只有 853×1080/906 高，多出来的
        // 141px 被收掉；宽度不动，纵向保持中心。
        assertEquals(853.0, locked.width, 1e-9)
        assertEquals(853.0 * 1080.0 / 906.0, locked.height, 1e-9)
        assertEquals(557.0, locked.left, 1e-9)
        assertEquals((1157.0 - locked.height) / 2.0, locked.top, 1e-9)
    }

    /**
     * 自查的第二条：交出去的矩形必须就是算出来的那一个。
     *
     * 为什么单独一条：第三次复报的假设一路都在问"算得对不对"，而"设到 SurfaceView 上的"
     * 可能是另一个值（另一处布局、旧值、被谁覆盖）。差 1px 以内算取整，超过就是不成立。
     */
    @Test
    fun `交出去的矩形与算出来的差超过一像素判不成立`() {
        val computed = RenderRect(0.0, 190.0, 908.0, 908.0 * 738.0 / 1216.0, true)
        val audit = VideoGeometry.audit(
            computed = computed,
            applied = RenderRect(0.0, 190.0, 908.0, 932.0, false),
            frameWidth = 1216,
            frameHeight = 738,
            viewportWidth = 908.0,
            viewportHeight = 932.0,
            scale = 1.0,
            usedDesktopAspect = 1216.0 / 738.0,
            ackDesktopAspect = 1216.0 / 738.0,
            source = SourceRect.FULL,
        )
        assertTrue(!audit.ok)
        assertEquals("override", audit.reason)
        // 取整误差（半个像素以内）不算不成立。
        val rounded = VideoGeometry.audit(
            computed = computed,
            applied = RenderRect(0.0, 190.0, 908.0, (908.0 * 738.0 / 1216.0).roundToInt().toDouble(), true),
            frameWidth = 1216,
            frameHeight = 738,
            viewportWidth = 908.0,
            viewportHeight = 932.0,
            scale = 1.0,
            usedDesktopAspect = 1216.0 / 738.0,
            ackDesktopAspect = 1216.0 / 738.0,
            source = SourceRect.FULL,
        )
        assertTrue("半像素取整不该被判成覆盖", rounded.ok)
    }

    /**
     * 自查的第三条：没放大时矩形不许超出视口。
     *
     * 「缩放后画面不全」在现场是 1.5x，但也有 1x 就出界的形态（stage 尺寸与视口不是同一个数）；
     * 1x 出界只能是几何错了 —— 这条把它变成一行日志，而不是用户的抱怨。
     */
    @Test
    fun `1x 时矩形超出视口判不成立`() {
        val rect = RenderRect(-10.0, 0.0, 1080.0, 607.5, false)
        val audit = VideoGeometry.audit(
            computed = rect,
            applied = rect,
            frameWidth = 1920,
            frameHeight = 1080,
            viewportWidth = 1080.0,
            viewportHeight = 2400.0,
            scale = 1.0,
            usedDesktopAspect = 16.0 / 9.0,
            ackDesktopAspect = 16.0 / 9.0,
            source = SourceRect.FULL,
        )
        assertTrue(!audit.ok)
        assertEquals("outside", audit.reason)
    }

    /**
     * 桌面比例必须**由声明的桌面尺寸**给出（现场那一对错帧也不能改写它）。
     *
     * 现场：`画面 796×1080`（解码器报的帧）、`裁剪 591,0 906×1080 → 906×1080`、桌面 1920×1080。
     * 帧优先的算法（NYCD-149）算出 796/1080 ÷ (906/1920) = 1.56，于是桌面被当成 16:10，
     * 裁剪槽位画成 853×1157（真值 853×1017），落点还偏到视口外。
     */
    @Test
    fun `桌面比例取声明的桌面尺寸，帧的测量误差不改写它`() {
        val source = SourceRect.fromCrop(1920, 1080, 591, 0, 906, 1080)
        val used = VideoGeometry.desktopAspectFor(1920, 1080, 796, 1080, source)
        assertEquals("桌面比例必须是 16:9", 16.0 / 9.0, used, 1e-9)
        val driftFromFrame = VideoGeometry.desktopAspect(796, 1080, source)
        assertEquals("帧口径算出的是那个错值（钉住它为什么错）", 1.56, driftFromFrame, 5e-3)
        // 帧与它覆盖的桌面块不一致这件事必须被算成一个可断言的数（13.8%）。
        val crop = VideoGeometry.cropDrift(796, 1080, source, used)
        assertEquals(0.1214, crop, 5e-4)
        assertEquals("帧与桌面块一致时必须是 0", 0.0,
            VideoGeometry.cropDrift(906, 1080, source, used), 1e-9)
    }

    /**
     * 生产链路（`RemoteViewport`）在**现场那一对数字**下的结论：桌面 16:9、裁剪槽位 853×1017。
     *
     * 改前（帧优先）这里算出来的是 853×1157：桌面被当成 16:10，画面比它覆盖的那块桌面
     * 高 13.8%，位置还偏到视口右外 —— 读数仍然自洽（"等比"比的是帧），用户看到的是画面不全。
     */
    @Test
    fun `现场的数字下生产链路的桌面比例与槽位必须是 16 比 9 的`() {
        val vp = RemoteViewport()
        vp.setRemoteSize(1920, 1080)
        vp.setFrameSize(796, 1080)
        vp.setSource(SourceRect.fromCrop(1920, 1080, 591, 0, 906, 1080))
        assertTrue(vp.applyPinch(1205.0, 2400.0, 602.5, 1200.0, 1.5))
        assertEquals("桌面比例被帧的测量误差改写", 16.0 / 9.0, vp.aspectRatio, 1e-9)
        val fit = vp.fit(1205.0, 2400.0)
        // 桌面内容：1205 宽 ×1.5 = 1807.5；高 1807.5×9/16 = 1016.72。
        // 裁剪槽位是整个桌面高度（source.height = 1），所以"没有变形时"这一帧的高度就是 1016.72。
        assertEquals(1205.0 * 1.5 * 9.0 / 16.0, fit.contentHeight, 1e-6)
        assertEquals("这一帧的宽高比必须等于帧自己的", 0.0, drift(fit, 796, 1080), VideoGeometry.ASPECT_EPSILON)
    }

    /**
     * 捏合增量 → 倍数**逐帧线性**（任务书要求的那条断言）。
     *
     * 改前的问题不在乘法（`applyPinch` 一直是 `scale × factor`），而在**读数只有一位小数**：
     * 1.51/1.53/1.55 全写成 `1.5x`，用户看到的就是"固定档位"。这条钉住两件事：
     * 倍数严格等于逐帧连乘（没有量化、没有只在松手时应用一次），且画面宽度每帧都在变、
     * 相邻增量之比恒等于手势增量之比（没有吸附/跳档）。
     */
    @Test
    fun `捏合增量逐帧线性且画面宽度连续变化`() {
        val vp = RemoteViewport()
        vp.setRemoteSize(1920, 1080)
        val factor = 1.02
        var expected = 1.0
        var lastWidth = vp.fit(1205.0, 2400.0).contentWidth
        val deltas = mutableListOf<Double>()
        repeat(40) { step ->
            assertTrue(vp.applyPinch(1205.0, 2400.0, 602.5, 1200.0, factor))
            expected *= factor
            assertEquals("第 $step 帧之后倍数必须等于逐帧连乘", expected, vp.scale, 1e-12)
            val width = vp.fit(1205.0, 2400.0).contentWidth
            assertTrue("第 $step 帧画面宽度没有变（= 只在松手时应用一次）", width > lastWidth)
            deltas += width - lastWidth
            lastWidth = width
        }
        for (i in 1 until deltas.size) {
            assertEquals("第 ${i} 帧的增量跳档了", factor, deltas[i] / deltas[i - 1], 1e-6)
        }
    }

}
