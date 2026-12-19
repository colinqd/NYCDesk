package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 可视区上报在**静态画面**上必须是常量（NYCD-312 现场：画面不定时缩放）。
 *
 * 现场取证（`.217`，2026-12-19 16:02:21–16:02:27，主控端 `viewport_mode` 自己记着
 * `idle_ms=372994` —— 用户六分钟没碰过屏幕）：
 *  * 被控端自适应的目标码率从 2300 升回 3200，主控端的裁剪判据于是切回整帧、报
 *    `device=1920×1080`；被控端把编码宽度升到 1920；
 *  * 上一档裁剪的残余帧（1020×1080）晚到，主控端把它当成**新桌面**，又报 `device=1020×1080`；
 *  * 被控端把宽度压回 1020，再升回 1920 —— 宿主日志 0.4 秒内三次
 *    `adaptive step=resolution ... reason=viewport_cap`，客户端几何跟着 0.94 ↔ 1.78 重摆两次。
 *
 * 三条职责在这里钉死：
 *  1. 上报值不许随被控端的**输出**翻（它每翻一次就是一次编码器重配 + 一颗 IDR）；
 *  2. 窄于声明桌面的帧是编码产物（降档帧、上一档的残余帧），不许改写桌面形状与 1:1 密度；
 *  3. 桌面宽度取「帧宽」与「声明宽度」的**大者** —— 两个方向都不许把另一边裁掉。
 */
class ViewportStabilityTest {

    private val boxWidth = 1216.0
    private val boxHeight = 2640.0

    private fun viewport() = RemoteViewport().apply {
        setRemoteSize(1920, 1080)
        setFrameSize(1920, 1080)
    }

    /**
     * 现场那一分钟的帧尺寸序列：被控端在 1920 / 1020 / 1216 之间来回重配，用户一下都没动。
     *
     * 上报值一变，被控端就要重配编码器并等一颗 IDR；一条会话里出现两次以上，用户看到的
     * 就是「画面自己在缩放」。这个夹具同时覆盖了「目标码率 2300↔3200」那一轮（它只通过
     * 裁剪判据间接影响上报，判据已在 NYCD-312 里删掉）。
     */
    @Test
    fun `静止一分钟里帧尺寸被反复重配，上报值不许跟着翻`() {
        val viewport = viewport()
        val gate = ViewportReportGate()
        val frames = listOf(1920 to 1080, 1020 to 1080, 1920 to 1080, 1216 to 684)
        var sent = 0
        for (tick in 0 until 60) {
            val (width, height) = frames[tick % frames.size]
            viewport.setFrameSize(width, height)
            val report = viewport.report(boxWidth, boxHeight)
                ?: error("几何应当可上报")
            if (gate.accept(report)) sent++
        }
        assertEquals("静态画面的可视区只该有一条上报", 1, sent)
    }

    /**
     * 换档途中到达的上一档残余帧：整帧语义下它是 1020×1080，而 ack 声明桌面是 1920×1080。
     *
     * 把窄帧当成新桌面有两个后果，两个都在现场出现过：
     *  * `device_px_width` 报成 1020 → 被控端把上限压到 1020（`adaptive step=resolution ... to=1020`）；
     *  * 桌面宽高比变成 0.94 → 画面被摆成一个竖长条（`video_geom_mismatch reason=desktop drift=47%`）。
     */
    @Test
    fun `窄帧不是新桌面：残余的 1020×1080 不许把桌面改成 1020`() {
        val viewport = viewport()
        // 上一档裁剪/降采样留下的帧晚到。
        viewport.setFrameSize(1020, 1080)
        assertEquals("桌面宽高比不许被残余帧改写", 1920.0 / 1080.0, viewport.aspectRatio, 1e-9)
        assertEquals("桌面宽度不许被残余帧改写", 1920, viewport.remoteWidth)
        val report = viewport.report(boxWidth, boxHeight) ?: error("几何应当可上报")
        assertEquals("device_px_width 是整块桌面的像素，不是这一帧的像素", 1216, report.devicePxWidth)
    }

    /**
     * **帧先到、ack 后到**（NYCD-315 人审：转屏就是这样，`viewport_ack` 只在主控端发过
     * `session.viewport` 之后才会回来）。
     *
     * 窄帧判据此时会保留旧桌面，导致上报值逐字段不变 —— 若闸门因此吞掉这一条上报，ack 永远
     * 不来，桌面就被冻在旧宽高比里，只有用户恰好做一次手势才自愈。所以帧尺寸一变，闸门必须
     * 重新认一次（`MainActivity.onRemoteVideoSize` 里的 `viewportReportGate.reset()`）：
     * 这一条上报的 rect/device 与上一份相同，被控端回 Static、不重配编码器，只带回新的
     * `source_*`；ack 到家之后窄帧判据自然解除。
     */
    @Test
    fun `帧先到 ack 后到：桌面真的换了要能自愈`() {
        val viewport = viewport()
        val gate = ViewportReportGate()
        assertTrue("首帧先报一次", gate.accept(viewport.report(boxWidth, boxHeight)!!))

        // 帧先到：桌面转成竖屏（1080x1920），ack 还没来。
        viewport.setFrameSize(1080, 1920)
        assertEquals("ack 之前不许把 1080 宽的帧当桌面", 16.0 / 9.0, viewport.aspectRatio, 1e-9)
        val asked = viewport.report(boxWidth, boxHeight)!!
        // 新事实是"帧变了"，不是"上报值变了"：闸门必须被显式重置一次，否则这一条发不出去。
        assertFalse("没有重置时闸门会吞掉它（这正是回归的形态）", gate.accept(asked))
        gate.reset()
        assertTrue("帧变了就必须再上报一次，否则 ack 永远不来", gate.accept(asked))

        // ack 带回新桌面声明：窄帧判据解除，按帧的形状走。
        viewport.setRemoteSize(1080, 1920)
        assertEquals(1080.0 / 1920.0, viewport.aspectRatio, 1e-9)
        assertEquals(1080, viewport.remoteWidth)
        val after = viewport.report(boxWidth, boxHeight)!!
        assertTrue("新桌面的上报是另一份几何", gate.accept(after))
    }

    /**
     * 被控端真的把桌面换成更窄的一对尺寸（换显示器 / 改分辨率）时，ack 的声明跟着变，
     * 主控端必须接受新桌面 —— 上面那条「窄帧不算桌面」不许变成"永远停在旧桌面"。
     */
    @Test
    fun `声明变了就是新桌面：1280x1024 的桌面必须被接受`() {
        val viewport = viewport()
        viewport.setFrameSize(1280, 1024)
        viewport.setRemoteSize(1280, 1024)
        assertEquals(1280, viewport.remoteWidth)
        assertEquals(1280.0 / 1024.0, viewport.aspectRatio, 1e-9)
        viewport.setFrameSize(1280, 1024)
        assertEquals("同一份声明下帧尺寸不该把它改回去", 1280, viewport.remoteWidth)
    }
}
