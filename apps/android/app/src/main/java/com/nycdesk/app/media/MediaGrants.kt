package com.nycdesk.app.media

/**
 * 本机用户对两路媒体的显式授权。默认**全关**。
 *
 * 规格 §3：授权只在本机、本进程生命周期内有效（不持久化、不能由远端唤起）。所以这里是
 * 一次性数据，不是设置项：每次进被控页都是关的，用户点开关才开。
 *
 * **本版未交付**：生产代码没有构造 [MediaGrants] 或调用 [MediaGrantGate.update] 的地方
 * （只有 `MediaGrantGateTest`），被控端媒体授权 UI 与接线留待后续；能力位恒 false。
 */
data class MediaGrants(val microphone: Boolean = false, val camera: Boolean = false)

/**
 * 协议里的流号（沿用桌面口径，`MediaHeader` 与 `session-channels` 同一张表）。
 *
 * 屏幕 0、摄像头 1 来自**桌面宿主**的既有约定；音频 3 来自 `MediaHeader.STREAM_AUDIO`
 * （schema_rev 24 定下的「音频走自己的流号」，2 是 client→host 保留）。
 */
object MediaStreams {
    const val SCREEN = 0
    const val CAMERA = 1
    const val AUDIO = MediaHeader.STREAM_AUDIO
}

/** 走 [MediaGrantGate] 的两路可选媒体（屏幕那一路由系统授权管，不走这里）。 */
enum class MediaStream(val streamId: Int) {
    Audio(MediaStreams.AUDIO),
    Camera(MediaStreams.CAMERA),
}

/**
 * 授权 → 「哪一路现在该开、该停」的判定（纯 Kotlin，可 JVM 单测）。
 *
 * 为什么单独一层而不是在 UI 回调里直接 `audio.start()`：授权状态会从多个地方重发
 * （开关点击、页面重建、会话重协商都会把同一份 [MediaGrants] 再交一遍）。
 * 在 UI 里直接启停，重复的相同状态会把麦克风反复打开——用户听到「咔」一声、
 * 系统录音指示器闪一下，而且 `AudioRecord` 重开期间会丢一块音频。
 *
 * [onSwitch] 是**唯一**的启停入口：授权关闭时这里一个回调都不会发出去，
 * 所以「授权关着但音频/摄像头在跑」在这条路径上不可能发生。
 *
 * **本版未交付**：[AndroidFrameSource.updateGrants] 在生产代码里零调用，这个门只有单测驱动；
 * 保留它是因为接线时它是「授权关着但麦克风/摄像头在跑」的唯一入口，不要删也不要绕过。
 */
class MediaGrantGate(private val onSwitch: (MediaStream, Boolean) -> Unit) {
    var grants: MediaGrants = MediaGrants()
        private set

    fun allows(stream: MediaStream): Boolean = when (stream) {
        MediaStream.Audio -> grants.microphone
        MediaStream.Camera -> grants.camera
    }

    /** 只在**变化**时回调；每路各一次，顺序固定（先音频后摄像头）。 */
    fun update(next: MediaGrants) {
        if (next == grants) return
        val previous = grants
        grants = next
        if (previous.microphone != next.microphone) onSwitch(MediaStream.Audio, next.microphone)
        if (previous.camera != next.camera) onSwitch(MediaStream.Camera, next.camera)
    }

    /** 会话结束：一律回到全关。已经关着的路不发回调（没有东西要停）。 */
    fun revokeAll() = update(MediaGrants())
}
