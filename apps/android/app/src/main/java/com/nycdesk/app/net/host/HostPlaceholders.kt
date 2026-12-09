package com.nycdesk.app.net.host

/**
 * 采集端尚未接入时的占位帧源：**不产生帧，也不假装有画面**。
 *
 * 存在理由只有一个：NYCD-191 要能把"服务 + TLS + SRP + 端口/通知/状态机"这条链路独立
 * 验完，而采集与编码是 192 的交付物。`needsUserConsent()` 返回 false——它不采集屏幕，
 * 就不该让用户看到一次毫无用途的屏幕录制授权框。192 的实现会把这里换成
 * `AndroidFrameSource`（由 `HostEngine.frames` 注入）。
 */
class NullFrameSource : FrameSource {

    override fun start(sink: (EncodedFrame) -> Unit, onError: (String) -> Unit) = Unit

    override fun stop() = Unit

    override fun updateQuality(maxWidth: Int, fps: Int, bitrateKbps: Int) = Unit

    override fun needsUserConsent(): Boolean = false
}

/**
 * 注入实现尚未接入时的占位：明确报"不可用"，但不抛、不吞事件。
 *
 * 它不会让会话失败（画面/认证仍然可验），但界面必须把 `notReadyReason()` 显示出来——
 * 用户看到"被控中"却点了没反应，原因就在这里。
 */
class UnavailableInputSink(
    private val reason: String = "输入注入尚未就绪",
) : InputSink {

    override fun isReady(): Boolean = false

    override fun notReadyReason(): String = reason

    override fun onPointer(action: Int, x: Float, y: Float, button: Int, deltaX: Float, deltaY: Float) = Unit

    override fun onKey(action: Int, keysym: Int, text: String?) = Unit

    override fun onWheel(deltaX: Int, deltaY: Int) = Unit

    override fun releaseAll() = Unit
}
