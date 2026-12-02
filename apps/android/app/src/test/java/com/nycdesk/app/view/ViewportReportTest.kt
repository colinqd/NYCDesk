package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 可视区上报的**触发语义**（NYCD-105：无手势时 `viewport_out`/`viewport_ack` 3.3Hz 自激）。
 *
 * 为什么这条必须是单测：真机上的形态是「acK 回来 → 面板读数重写 → 布局 pass → 又上报 →
 * 又 ack」，整条闭环跨了 UI 线程、控件、网络三段，没有哪一段的日志能单独说明"是布局
 * 被当成了几何变化"。把判据收成 [ViewportReportGate] + [ViewportReporter] 之后，
 * "同样的几何在 N 秒里会发几次"就成了一个可以在 JVM 里按毫秒推进的纯逻辑问题。
 *
 * 口径：0..10000 的协议归一整数；防抖 300ms（= 3.3Hz，正是真机实测的一对/0.3s）。
 */
class ViewportReportTest {

    private val viewport = RemoteViewport()
    private val reporter = ViewportReporter()
    private val gate = ViewportReportGate()

    private fun report(): ViewportReport =
        viewport.report(1260.0, 2200.0) ?: error("几何应当可上报")

    /**
     * 推进 [durationMs] 毫秒，每毫秒一次：布局 pass 按 [layoutPassEveryMs] 发生，
     * 每个 pass 都走一遍生产路径（`requestViewportReport` 的判据 + reporter 的排期）。
     * 返回真正发出去的条数。
     */
    private fun run(
        durationMs: Long,
        layoutPassEveryMs: Long,
        afterPass: ((Long) -> Unit)? = null,
    ): Int {
        var sent = 0
        var nextPass = 0L
        for (now in 0L..durationMs) {
            if (now == nextPass) {
                nextPass += layoutPassEveryMs
                if (gate.accept(report())) {
                    reporter.onEvent(now)
                }
                afterPass?.invoke(now)
            }
            if (reporter.nextDueInMs(now) == 0L) {
                sent++
                reporter.markSent()
            }
        }
        return sent
    }

    @Test
    fun `同一份几何第二次不登记`() {
        assertTrue(gate.accept(report()))
        assertFalse(gate.accept(report()))
        assertFalse(gate.accept(report()))
    }

    @Test
    fun `reset 之后同样的几何还要能再登记`() {
        assertTrue(gate.accept(report()))
        gate.reset()
        // 两个场景：上报没发出去（通道坏了）与换了会话。两者都要求"从头再来"。
        assertTrue(gate.accept(report()))
    }

    @Test
    fun `布局 pass 不再是几何事件：10 秒只发首帧那一条`() {
        // 真机上出问题的那条节拍：每 0.3s 一次布局 pass（ack 回来就重写面板读数），
        // 而几何一次都没变。改前这里会换回 33 条上报 + 33 条 ack。
        val sent = run(durationMs = 10_000, layoutPassEveryMs = 300)
        assertEquals("首帧那一条之后不该再有上报", 1, sent)
    }

    @Test
    fun `几何真的变了才多一条，然后重新静默`() {
        var zoomed = false
        val sent = run(durationMs = 10_000, layoutPassEveryMs = 300) { now ->
            // 第 3 秒用户捏合到 2x：几何变了，应当且只应当多一条上报。
            if (!zoomed && now == 3_000L) {
                zoomed = true
                viewport.setRemoteSize(1920, 1080)
                viewport.applyPinch(1260.0, 2200.0, 630.0, 1100.0, 2.0)
            }
        }
        assertEquals("首帧 1 条 + 捏合 1 条", 2, sent)
    }

    @Test
    fun `上报值取自几何：2x 时可视区是桌面的一半、设备像素是整块控件`() {
        viewport.setRemoteSize(1920, 1080)
        viewport.applyPinch(1260.0, 2200.0, 630.0, 1100.0, 2.0)
        val report = report()
        // 竖屏 1260x2200 里 16:9 桌面按 contain 摆放：内容宽 1260、高 708.75，2x 之后
        // 可视区宽 = 1260/2 桌面像素的一半屏宽 → 归一宽度 0.5。
        assertEquals(5000, report.width)
        assertEquals(10000, report.height)
        // device_* 是"这块可视区在屏幕上占多少像素"：放大态宽度仍是整块控件宽
        // （1260），而 2x 后的内容高 708.75×2=1417.5 还没铺满 2200 高的舞台，
        // 所以纵向可视区是整块桌面、只占 1418 像素（2026-12-02 真机 1216x1368 同形）。
        assertEquals(1260, report.devicePxWidth)
        assertEquals(1418, report.devicePxHeight)
        assertEquals(2.0, report.scale, 1e-9)
    }

    @Test
    fun `闭环的节拍由防抖决定：每次都登记时 10 秒就是 33 条`() {
        // 这条不是"行为应该如此"，而是把**旧路径的节拍**钉成一个可复现的数字：一旦布局 pass
        // 被当成几何变化（改前的真实形态），闭环就是"上报 → ack → 重写读数 → 布局 pass →
        // 再上报"，周期 = 防抖窗口 300ms + 一次 ack 往返（这里取 1ms）。10 秒 33 条 ≈ 3.3Hz，
        // 与真机实测的一对/0.3s 对齐。写成用例是为了让"自激周期从哪来"有能对着代码读的答案。
        var sent = 0
        var nextPass = 0L
        for (now in 0L..10_000L) {
            if (now == nextPass) {
                nextPass += 301L
                reporter.onEvent(now)  // 旧路径：不看几何，布局 pass 就是一次事件
            }
            if (reporter.nextDueInMs(now) == 0L) {
                sent++
                reporter.markSent()
            }
        }
        assertEquals(33, sent)
    }

    @Test
    fun `框还没布局完就不上报`() {
        assertNull(viewport.report(0.0, 0.0))
        assertNull(viewport.report(1260.0, 0.0))
    }
}
