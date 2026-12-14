package com.nycdesk.app.media

/**
 * 摄像头那一路的播放面：**一个**解码器槽 + 两个帧计数（NYCD-263）。
 *
 * 用户 2026-12-14：「现在的播放画面位于控制页面的文件按钮下面。你可以延用了以前的摄像头
 * 播放页面。需要删除。」—— 控制页上那一块是第二个播放面，而它的帧来源是按「画面层小窗
 * 是否可见」分发的：同一个会话里两处都能当播放面，帧被分到哪一块取决于页面可见性，
 * 用户看到的就是一块永远不动的黑框。
 *
 * 判据只有一条：**帧交给当前绑着的那个解码器，与任何页面/窗口的可见性无关。**
 * 单独成类是为了它能被 JVM 用例逐帧驱动 —— 写死在 Activity 里就只能靠真机碰，
 * 而 12-14 的现场日志里连「有几帧真交给了解码器」都读不出来。
 */
class CameraPlayback<T : FrameSink>(private val slot: DecoderSlot<T>) {

    /** 会话层交出来的整帧数（= 装配器收齐的帧，不代表解出来过）。 */
    @Volatile
    var framesIn: Long = 0L
        private set

    /** 真的交给解码器的帧数（0 = 没有解码器，或解码器没绑上）。 */
    @Volatile
    var framesDelivered: Long = 0L
        private set

    fun hasDecoder(): Boolean = slot.current() != null

    /** 某块 Surface 可用了：需要时建解码器（复用判据在 [DecoderSlot] 里）。 */
    fun onSurfaceReady(surface: Any?, create: () -> T): Boolean = slot.acquire(surface, create)

    /** surface 销毁：只拆绑在它身上的那一个（换 surface 时 created 可能先于 destroyed）。 */
    fun onSurfaceGone(surface: Any) = slot.releaseIf(surface)

    fun release() = slot.release()

    /** 收到一整帧：只交给当前解码器。没有解码器就丢，但计数留痕（否则「没画面」无从归因）。 */
    fun submit(frame: VideoFrameAssembler.CompleteFrame) {
        framesIn++
        val sink = slot.current() ?: return
        framesDelivered++
        sink.submit(frame)
    }
}
