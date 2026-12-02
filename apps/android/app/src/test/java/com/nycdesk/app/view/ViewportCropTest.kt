package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import kotlin.math.roundToInt
import org.junit.Test

/**
 * 可视区裁剪相关的纯逻辑（schema_rev 22）：
 *   * [SourceRect]：帧内比例 ↔ 桌面比例；退化输入回整帧；
 *   * [RemoteViewport.visibleRect]：上报给被控端的窗口必须与「看到的」逐像素一致；
 *   * [ViewportReportGate]：几何没变就不上报（时间窗已经删掉，见类注释）。
 *
 * 为什么这些必须钉住而不是靠真机看：三者的错法都**不报错** —— 落点偏一段（裁剪偏移）、
 * 窗口报大一圈（被控端多裁一点）、每一下点按都重发一条（多一次 RTT 与被控端重算），
 * 真机上只表现为"有点糊"或"有点偏"，没人能从截图里看出来。
 */
class ViewportCropTest {

    // ---- SourceRect ----

    @Test
    fun `整帧时换算与旧口径逐位一致`() {
        val (x, y) = SourceRect.FULL.toDesktop(0.25, 0.75)
        assertEquals(0.25, x, 1e-12)
        assertEquals(0.75, y, 1e-12)
        assertTrue(SourceRect.FULL.isFull)
    }

    @Test
    fun `帧内比例经 source 换成桌面比例`() {
        // 这一帧是桌面正中的一半（0.25..0.75）：帧内正中 = 桌面正中。
        val source = SourceRect.fromCrop(1920, 1080, 480, 270, 960, 540)
        assertEquals(0.25, source.left, 1e-12)
        assertEquals(0.5, source.width, 1e-12)
        val (x, y) = source.toDesktop(0.5, 0.5)
        assertEquals(0.5, x, 1e-12)
        assertEquals(0.5, y, 1e-12)
        // 帧的左上角 = 桌面的 (0.25, 0.25)。
        val (left, top) = source.toDesktop(0.0, 0.0)
        assertEquals(0.25, left, 1e-12)
        assertEquals(0.25, top, 1e-12)
    }

    @Test
    fun `帧内越界（黑边里的点击）夹到桌面边缘，而不是落到裁剪偏移之外`() {
        val source = SourceRect.fromCrop(1920, 1080, 960, 540, 960, 540)
        val (x, y) = source.toDesktop(-3.0, 7.0)
        assertEquals(0.5, x, 1e-12)
        assertEquals(1.0, y, 1e-12)
    }

    @Test
    fun `退化裁剪窗口一律回整帧`() {
        assertTrue(SourceRect.fromCrop(0, 1080, 0, 0, 960, 540).isFull)
        assertTrue(SourceRect.fromCrop(1920, 1080, 0, 0, 0, 540).isFull)
        // 越界（裁剪窗口超出源帧）：宁可整帧，也不要按错比例把画面与落点一起带偏。
        assertTrue(SourceRect.fromCrop(1920, 1080, 1500, 0, 960, 540).isFull)
    }

    @Test
    fun `反解回到帧内比例`() {
        val source = SourceRect.fromCrop(1920, 1080, 480, 270, 960, 540)
        val (u, v) = source.toFrame(0.25, 0.75)
        assertEquals(0.0, u, 1e-12)
        assertEquals(1.0, v, 1e-12)
    }

    // ---- RemoteViewport.visibleRect ----

    @Test
    fun `1x 适应窗口时可视区就是整帧`() {
        val viewport = RemoteViewport()
        viewport.setRemoteSize(1920, 1080)
        val rect = viewport.visibleRect(800.0, 600.0)
        assertEquals(0.0, rect.left, 1e-9)
        assertEquals(0.0, rect.top, 1e-9)
        assertEquals(1.0, rect.width, 1e-9)
        assertEquals(1.0, rect.height, 1e-9)
    }

    @Test
    fun `放大 2x 时可视区按两轴各自收缩`() {
        val viewport = RemoteViewport()
        viewport.setRemoteSize(1920, 1080)
        // 以画面中心为锚捏合 2 倍。4:3 的控件里放 16:9 的帧：fit 后内容是 800x450，
        // 放大 2 倍是 1600x900 —— 横向占满 800/1600 = 1/2，纵向 600/900 = 2/3。
        // 两轴**不同**正是这一条要钉的：按同一个比例算两轴会在 4:3 设备上把纵向多裁 1/6。
        val base = viewport.fit(800.0, 600.0)
        viewport.applyPinch(
            800.0, 600.0,
            base.offsetX + base.contentWidth / 2.0,
            base.offsetY + base.contentHeight / 2.0,
            2.0,
        )
        val rect = viewport.visibleRect(800.0, 600.0)
        assertEquals(0.5, rect.width, 1e-9)
        assertEquals(2.0 / 3.0, rect.height, 1e-9)
        assertEquals(0.25, rect.left, 1e-9)
        assertEquals(1.0 / 6.0, rect.top, 1e-9)
    }

    @Test
    fun `裁剪帧回来之后可视区不随 source 收缩（同一块桌面仍是同一块）`() {
        // 这条钉的是 2026-12-02 真机那条链：放大到 2x → 双指平移（松手触发上报）→ 被控端
        // 裁回这一块 → 可视区若按「帧」算就会再缩一圈，下一帧裁得更小，几轮之后就只剩一条。
        val viewport = RemoteViewport()
        viewport.setRemoteSize(1920, 1080)
        viewport.applyPinch(800.0, 600.0, 400.0, 300.0, 2.0)
        val visible = viewport.visibleRect(800.0, 600.0)
        assertEquals(0.25, visible.left, 1e-9)
        assertEquals(0.5, visible.width, 1e-9)

        // 被控端按上报的这一块裁剪（960x720 桌面像素，输出 800x600 设备像素）。
        viewport.offerFrame(SourceRect.fromCrop(1920, 1080, 480, 180, 960, 720), 1920, 1080)
        viewport.commitOfferedFrame()

        val after = viewport.visibleRect(800.0, 600.0)
        assertEquals("可视区跟着裁剪帧缩了一圈", visible.left, after.left, 1e-9)
        assertEquals("可视区跟着裁剪帧缩了一圈", visible.top, after.top, 1e-9)
        assertEquals("可视区跟着裁剪帧缩了一圈", visible.width, after.width, 1e-9)
        assertEquals("可视区跟着裁剪帧缩了一圈", visible.height, after.height, 1e-9)
    }

    @Test
    fun `裁剪是固定点：ack 之后再上报还是同一块`() {
        val viewport = RemoteViewport()
        viewport.setRemoteSize(1920, 1080)
        viewport.applyPinch(800.0, 600.0, 400.0, 300.0, 2.0)
        val asked = viewport.visibleRect(800.0, 600.0)
        // 被控端按 asked 裁（逐像素同值），主控端采纳之后必须再要同一块，
        // 否则「每收一次 ack 就换一次裁剪窗口」—— 每次换窗口都是一颗 IDR。
        viewport.offerFrame(asked, 1920, 1080)
        viewport.commitOfferedFrame()
        val askedAgain = viewport.visibleRect(800.0, 600.0)
        assertEquals(asked.left, askedAgain.left, 1e-9)
        assertEquals(asked.top, askedAgain.top, 1e-9)
        assertEquals(asked.width, askedAgain.width, 1e-9)
        assertEquals(asked.height, askedAgain.height, 1e-9)
    }

    @Test
    fun `上报的窗口与落点换算互逆`() {
        val viewport = RemoteViewport()
        viewport.setRemoteSize(1920, 1080)
        // 放大到两轴都溢出（4:3 的控件里放 16:9 的桌面），可视区 = 控件矩形。
        viewport.applyPinch(800.0, 600.0, 400.0, 300.0, 2.0)
        val rect = viewport.visibleRect(800.0, 600.0)
        viewport.offerFrame(rect, 1920, 1080)
        viewport.commitOfferedFrame()
        // 可视区左上角（控件原点）应当对应桌面里 rect.left/top 那一点。
        val fit = viewport.fit(800.0, 600.0)
        val (nx, ny) = fit.normalize(0.0, 0.0)
        // 容差 1（0..10000 刻度）：两处都经过一次 round，差一格是浮点累加而不是口径错。
        assertEquals(rect.left * 10000.0, nx.toDouble(), 1.0)
        assertEquals(rect.top * 10000.0, ny.toDouble(), 1.0)
    }

    // ---- ViewportReportGate ----

    @Test
    fun `几何没变就不上报`() {
        // 轻点一下也会走 onGestureEnd：几何一个字节没变，不该再叫被控端重算一遍裁剪。
        val gate = ViewportReportGate()
        gate.markSent(1000, 2000, 4000, 5000, 1260, 2200, 2.0)
        assertFalse(gate.shouldReport(1000, 2000, 4000, 5000, 1260, 2200, 2.0))
        assertTrue(gate.shouldReport(1001, 2000, 4000, 5000, 1260, 2200, 2.0))
        assertTrue(gate.shouldReport(1000, 2000, 4000, 5000, 1200, 2200, 2.0))
        assertTrue(gate.shouldReport(1000, 2000, 4000, 5000, 1260, 2200, 1.5))
    }

    @Test
    fun `第一次上报前永远该发`() {
        val gate = ViewportReportGate()
        assertTrue(gate.shouldReport(0, 0, 10000, 10000, 1260, 2200, 1.0))
    }

    @Test
    fun `发送失败不记账，下一次还发`() {
        // 通道刚坏又恢复：那一次失败的上报不能把下一次合法上报吞掉。
        val gate = ViewportReportGate()
        assertTrue(gate.shouldReport(0, 0, 5000, 10000, 630, 2200, 2.0))
        // 没调 markSent（发送失败）→ 同一条几何再来一次，仍然该发。
        assertTrue(gate.shouldReport(0, 0, 5000, 10000, 630, 2200, 2.0))
        gate.markSent(0, 0, 5000, 10000, 630, 2200, 2.0)
        assertFalse(gate.shouldReport(0, 0, 5000, 10000, 630, 2200, 2.0))
    }

    @Test
    fun `平移之后可视区变了就必须上报`() {
        val viewport = RemoteViewport()
        viewport.setRemoteSize(1920, 1080)
        viewport.applyPinch(800.0, 600.0, 400.0, 300.0, 2.0)
        val gate = ViewportReportGate()
        fun report() {
            val rect = viewport.visibleRect(800.0, 600.0)
            val px = viewport.visiblePixels(800.0, 600.0)
            val w = (rect.width * 10000.0).roundToInt()
            val h = (rect.height * 10000.0).roundToInt()
            if (gate.shouldReport(
                    (rect.left * 10000.0).roundToInt(), (rect.top * 10000.0).roundToInt(),
                    w, h, px.first.roundToInt(), px.second.roundToInt(), viewport.scale,
                )
            ) {
                gate.markSent(
                    (rect.left * 10000.0).roundToInt(), (rect.top * 10000.0).roundToInt(),
                    w, h, px.first.roundToInt(), px.second.roundToInt(), viewport.scale,
                )
            }
        }
        report()
        // 同一几何再来一次：不发。
        val rect = viewport.visibleRect(800.0, 600.0)
        assertFalse(
            gate.shouldReport(
                (rect.left * 10000.0).roundToInt(), (rect.top * 10000.0).roundToInt(),
                (rect.width * 10000.0).roundToInt(), (rect.height * 10000.0).roundToInt(),
                800, 600, 2.0,
            ),
        )
        // 平移 40px 之后：left 变了，必须发。
        assertTrue(viewport.applyPan(800.0, 600.0, 40.0, 0.0))
        val moved = viewport.visibleRect(800.0, 600.0)
        assertTrue(
            gate.shouldReport(
                (moved.left * 10000.0).roundToInt(), (moved.top * 10000.0).roundToInt(),
                (moved.width * 10000.0).roundToInt(), (moved.height * 10000.0).roundToInt(),
                800, 600, 2.0,
            ),
        )
    }

}
