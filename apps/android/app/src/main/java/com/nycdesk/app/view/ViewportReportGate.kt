package com.nycdesk.app.view

/**
 * 「这一次几何值得发一条 `session.viewport` 吗」的判定：与上一次**真正发出去**的那条
 * 逐字段相同就不发。
 *
 * 为什么这里不再有时间窗（旧实现是尾沿防抖 300ms）：所有触发点都是**离散事件** ——
 * 手势结束（`InputPadView.onGestureEnd`）、转屏/窗口尺寸变化、双击缩放、复位、会话建立。
 * 没有任何一条路径按帧调用它。所以那 300ms 不是「合并抖动」，而是「每一次手势结束都白白
 * 多等 300ms 才去换清晰度」—— 用户 2026-12-02 的原话「有明显延迟，不丝滑」正是这 300ms。
 * 同一帧内的重复触发由宿主的 post 去重负责（`MainActivity.scheduleViewportReport`），
 * 不需要再引入一个时间窗。
 *
 * 为什么按几何去重而不是「每次都发」：轻点一下也会走 `onGestureEnd`，几何一个字节没变。
 * 发了只是多一次 RTT 和一条 ack；不发则被控端不会被叫起来重算一遍裁剪。
 *
 * 比较的是 **wire 值**（Q16 归一矩形 / 设备像素 / 倍数）而不是内部 Double：两者相差
 * 1e-12 的浮点残留不该被当成「几何变了」，否则同一次手势会多报一条。
 */
class ViewportReportGate {
    private var last: WireGeometry? = null

    /** 与上一次发出去的那条相比，wire 上的几何变了吗。 */
    fun shouldReport(
        leftQ16: Int,
        topQ16: Int,
        widthQ16: Int,
        heightQ16: Int,
        devicePxWidth: Int,
        devicePxHeight: Int,
        scale: Double,
    ): Boolean = last != WireGeometry(
        leftQ16, topQ16, widthQ16, heightQ16, devicePxWidth, devicePxHeight, scale,
    )

    /**
     * 真发出去了才记账。
     *
     * 发送失败（通道已断）时调用方不能记账：否则一次失败的上报会把下一次合法的上报吞掉 ——
     * 旧实现的 `markSent` 注释里写的就是这条，别再引入一次。
     */
    fun markSent(
        leftQ16: Int,
        topQ16: Int,
        widthQ16: Int,
        heightQ16: Int,
        devicePxWidth: Int,
        devicePxHeight: Int,
        scale: Double,
    ) {
        last = WireGeometry(
            leftQ16, topQ16, widthQ16, heightQ16, devicePxWidth, devicePxHeight, scale,
        )
    }

    private data class WireGeometry(
        val left: Int,
        val top: Int,
        val width: Int,
        val height: Int,
        val deviceWidth: Int,
        val deviceHeight: Int,
        val scale: Double,
    )
}
