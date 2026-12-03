package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Test

/**
 * 绝对落点的端到端几何：**采集板上的一个像素 → 远端桌面上的一个物理像素**。
 *
 * 为什么单独成一份：`RemoteViewportTest` 断的是「fit 摆在哪、缩放/平移对不对」，
 * `ViewportCropTest` 断的是「帧比例经 source 换回桌面比例」，两者都在中间层。
 * 而用户看到的失败形态只有一种——手指按在哪儿，远端光标不在哪儿——它跨了**两个**换算：
 *
 *   pad 像素 --(内容矩形/缩放/平移/source)--> 桌面归一 0..10000 --(DisplayMap)--> 桌面物理像素
 *
 * 第二段不在本进程里（host 的 `DisplayMap::ToPhysical`），但它的口径是确定的：
 * `pixel = norm / 10000 × (extent − 1)`（用 extent−1，u=1 落在最后一个像素上而不是屏外一格）。
 * 这里把它写进夹具，于是「pad 点 → 远端物理像素」在 JVM 里可以被逐态断言 —— 四种状态
 * （1.0x / 2.0x / 平移后 / 转屏后）各钉一条，外加真实使用中最常见的那一种：2.0x 裁剪帧回来之后。
 *
 * 采集板与远端桌面的尺寸取**真机实测**那一组（M2012K10C：1080×2400 的采集板、1920×1080 的
 * 桌面）。理由与 CREW 的「夹具必须从生产者那一侧取值」同源：这套数字同时出现在
 * `host-measure.log`（真实的 x_norm/y_norm）和 `view_ack` 上报里，是链路上真正流动的值，
 * 不是谁另算一遍的理想值。
 */
class AbsoluteLandingTest {

    /** 远端桌面（被控端主屏）。 */
    private val desktopW = 1920
    private val desktopH = 1080

    /** 竖屏采集板：整块物理屏（edge-to-edge，导航条压在它上面）。 */
    private val padW = 1080.0
    private val padH = 2400.0

    /** 与 host 侧 `DisplayMap::ToPhysical` 同口径的归一化 → 物理像素。 */
    private fun physical(norm: Int, extent: Int): Double = norm / 10000.0 * (extent - 1)

    private fun viewport(): RemoteViewport = RemoteViewport().apply { setRemoteSize(desktopW, desktopH) }

    /**
     * 断言：采集板上的 ([padX], [padY]) 落到远端桌面的 ([expectX], [expectY])。
     *
     * 容差 0.6px 来自归一化的整数格：1 个归一单位 = 1919/10000 ≈ 0.19px，往返取整最多丢一格。
     */
    private fun assertLands(
        viewport: RemoteViewport,
        boxWidth: Double,
        boxHeight: Double,
        padX: Double,
        padY: Double,
        expectX: Double,
        expectY: Double,
        reason: String,
        desktopX: Int = desktopW,
        desktopY: Int = desktopH,
    ) {
        val fit = viewport.fit(boxWidth, boxHeight)
        val (normX, normY) = fit.normalize(padX, padY)
        assertEquals("$reason：远端像素 x（归一 $normX）", expectX, physical(normX, desktopX), 0.6)
        assertEquals("$reason：远端像素 y（归一 $normY）", expectY, physical(normY, desktopY), 0.6)
    }

    @Test
    fun `1_0x 竖屏：采集板铺满的整块桌面按 contain 落点`() {
        val vp = viewport()
        // 内容矩形 1080×607.5，居中：上黑边 896.25（=(2400-607.5)/2），不是 uiautomator
        // 报的 2316 那块可见区 —— 控件铺到整块物理屏，少算 84px 就会整体偏 75 个远端像素。
        val contentTop = (padH - padW / (desktopW.toDouble() / desktopH)) / 2.0
        assertLands(vp, padW, padH, padW / 2, contentTop + 607.5 / 2, 959.5, 539.5, "画面正中")
        assertLands(vp, padW, padH, 0.0, contentTop, 0.0, 0.0, "画面左上角")
        assertLands(vp, padW, padH, padW, contentTop + 607.5, 1919.0, 1079.0, "画面右下角")
        // 黑边里的点夹到画面边缘（用户点黑边是想点画面边上那个东西）。
        assertLands(vp, padW, padH, 540.0, 10.0, 959.5, 0.0, "上黑边里按下")
    }

    @Test
    fun `真机实测两点：采集板坐标与 host 收到的归一值逐格一致`() {
        // 2026-12-03 08:35 那次真机测量里两条**对得上手指**的记录
        // （host-measure.log 的 input_rx 与 target-events.jsonl 的 lbuttondown 互证）：
        //   adb tap 540 1250 → x_norm=5000 y_norm=5822 → 目标窗口 client (952,597)
        //   adb tap 700 1300 → x_norm=6481 y_norm=6645 → 目标窗口 client (1236,686)
        // 这两个点反解出的斜率 1.775/1.78 就是「pad 1px = 远端 1.78px」的理论值。
        val vp = viewport()
        val fit = vp.fit(padW, padH)
        // 容差 1 个归一格 = 1919/10000 ≈ 0.19 远端像素：真机那两个数就落在网格边界上
        // （按 896.25 的黑边算出来是 5823.0/6646.1，实测 5822/6645 —— 差一格是取整方向，
        // 不是映射错位；若基准换了，差的是几十上百格）。
        val (warmX, warmY) = fit.normalize(540.0, 1250.0)
        val (calX, calY) = fit.normalize(700.0, 1300.0)
        assertEquals("热身 tap 的归一 x", 5000.0, warmX.toDouble(), 1.0)
        assertEquals("热身 tap 的归一 y", 5822.0, warmY.toDouble(), 1.0)
        assertEquals("标定 tap 的归一 x", 6481.0, calX.toDouble(), 1.0)
        assertEquals("标定 tap 的归一 y", 6645.0, calY.toDouble(), 1.0)
        // 远端物理像素：1920 宽的桌面里这两点分别落在 959.5/539.5 与 1244.2/717.6。
        assertLands(vp, padW, padH, 700.0, 1300.0, 1244.2, 717.6, "标定 tap")
    }

    @Test
    fun `2_0x 居中：画面中心不动，两侧各露一半桌面`() {
        val vp = viewport()
        vp.applyPinch(padW, padH, padW / 2, padH / 2, 2.0)
        // 内容 2160×1215、原点 (-540, 592.5)：控件左边缘对应桌面 25%，右边缘对应 75%。
        assertLands(vp, padW, padH, padW / 2, 1200.0, 959.5, 539.5, "放大后画面中心仍居中")
        assertLands(vp, padW, padH, 0.0, 1200.0, 479.75, 539.5, "控件左边缘 = 桌面 1/4")
        assertLands(vp, padW, padH, padW, 1200.0, 1439.25, 539.5, "控件右边缘 = 桌面 3/4")
    }

    @Test
    fun `2_0x 平移后：落点跟着画面走，不跟手指的原始屏幕位置走`() {
        val vp = viewport()
        vp.applyPinch(padW, padH, padW / 2, padH / 2, 2.0)
        vp.applyPan(padW, padH, 200.0, 0.0)
        // 画面右移 200px（内容跟着手指走）：控件左边缘现在对着桌面 340/2160 = 15.7%。
        assertLands(vp, padW, padH, 0.0, 1200.0, 302.0, 539.5, "平移后左边缘")
        assertLands(vp, padW, padH, padW / 2, 1200.0, 782.05, 539.5, "平移后画面中心")
        assertLands(vp, padW, padH, padW, 1200.0, 1261.55, 539.5, "平移后右边缘")
    }

    @Test
    fun `转屏后（横屏采集板）：按新的内容矩形换算，黑边左右留`() {
        val vp = viewport()
        // 2400×1080 的采集板装 16:9 的桌面：宽度顶满不了，左右各留 240 黑边，
        // 高度顶满 —— 与竖屏是**另一支** contain 分支（旧实现曾把横向原点全算成 0）。
        assertLands(vp, padH, padW, padH / 2, padW / 2, 959.5, 539.5, "横屏画面正中")
        assertLands(vp, padH, padW, 240.0, 0.0, 0.0, 0.0, "横屏画面左上角")
        assertLands(vp, padH, padW, 2160.0, 1080.0, 1919.0, 1079.0, "横屏画面右下角")
        assertLands(vp, padH, padW, 20.0, 540.0, 0.0, 539.5, "左黑边里按下 → 画面左边缘")
    }

    @Test
    fun `2_0x 裁剪帧回来之后：落点仍按桌面算，不按帧算`() {
        val vp = viewport()
        vp.applyPinch(padW, padH, padW / 2, padH / 2, 2.0)
        // 2x 居中时可视区在桌面上是 x∈[25%,75%]、纵向占满 —— 这是上报给被控端的裁剪窗口。
        val reported = vp.visibleRect(padW, padH)
        assertEquals("上报的裁剪窗口 x", 0.25, reported.left, 1e-9)
        assertEquals("上报的裁剪窗口 宽", 0.5, reported.width, 1e-9)
        assertEquals("上报的裁剪窗口 y", 0.0, reported.top, 1e-9)
        assertEquals("上报的裁剪窗口 高", 1.0, reported.height, 1e-9)

        // 被控端照这个窗口裁一帧回来（这一帧的像素尺寸不进任何几何）。
        vp.offerFrame(reported, desktopW, desktopH)
        vp.commitOfferedFrame()

        // 帧只覆盖桌面的一半，但手指落在采集板上的同一处必须仍然指向桌面上同一点：
        // 漏掉 source 这层换算，放大后的点击就会整体偏到左上角（而且偏多少取决于裁在哪儿）。
        assertLands(vp, padW, padH, padW / 2, 1200.0, 959.5, 539.5, "裁剪帧：画面中心")
        assertLands(vp, padW, padH, 0.0, 1200.0, 479.75, 539.5, "裁剪帧：控件左边缘（帧的左边缘）")
        assertLands(vp, padW, padH, padW, 1200.0, 1439.25, 539.5, "裁剪帧：控件右边缘（帧的右边缘）")
    }

    @Test
    fun `断线重连：上一段会话的裁剪窗口与桌面尺寸不许带进新会话`() {
        // 这段状态在 App 里能停留很久：放大 2x → 平移 → 松手（ack 回来、裁剪生效）→ 用户点「重连」。
        val vp = viewport()
        vp.applyPinch(padW, padH, padW / 2, padH / 2, 2.0)
        vp.offerFrame(vp.visibleRect(padW, padH), desktopW, desktopH)
        vp.commitOfferedFrame()
        assertEquals("重连前应当处在裁剪态", 0.25, vp.source.left, 1e-9)

        // 会话结束。下一个被控端的桌面换成了 2560×1440，并且是从整帧开始的。
        vp.resetForNewSession()
        assertEquals("source 必须回到整帧", SourceRect.FULL, vp.source)
        assertEquals("暂存的 ack 必须丢掉（否则会在新会话第一帧上屏时落地）", false, vp.hasOfferedFrame)
        assertEquals("桌面尺寸回到未知，等新会话的第一帧", null, vp.remoteWidth)
        vp.setRemoteSize(2560, 1440)

        // 新会话第一帧：1080×2400 的采集板装 2560×1440 的桌面 = 内容 1080×607.5、上黑边 896.25。
        assertLands(
            vp, padW, padH, padW / 2, 896.25 + 607.5 / 2, 1279.5, 719.5, "重连后画面正中", 2560, 1440,
        )
        assertLands(vp, padW, padH, 0.0, 896.25, 0.0, 0.0, "重连后画面左上角", 2560, 1440)

        // 而「回 1x」（双击缩回 / 缩放胶囊）走的是 reset()：那时手里还是裁剪帧，
        // 把 source 一起清掉会让这一帧按整块桌面重摆一次 —— 画面先跳一下再被下一帧纠正
        // （2026-12-02 真机「放大 2x 平移后画面缩回」的同一类症状）。两个复位必须分开。
        val zoomOnly = viewport()
        zoomOnly.applyPinch(padW, padH, padW / 2, padH / 2, 2.0)
        zoomOnly.offerFrame(zoomOnly.visibleRect(padW, padH), desktopW, desktopH)
        zoomOnly.commitOfferedFrame()
        zoomOnly.reset()
        assertEquals("回 1x 不该改这一帧覆盖哪一块桌面", 0.25, zoomOnly.source.left, 1e-9)
        assertEquals("回 1x 不该改桌面尺寸", desktopW, zoomOnly.remoteWidth)
    }
}
