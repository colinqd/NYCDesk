package com.nycdesk.app.media

import android.view.Surface

/**
 * 一个**已经启动**的编码器实例。生产实现是 MediaCodec（[H264SurfaceCodec]），
 * 单测里是可数的假件——「降规格真的重建了编码器」这条断言只能靠这里的开/关计数来钉。
 */
internal interface VideoCodecHandle<out S> : AutoCloseable {
    val spec: VideoFormatSpec

    /** 编码器输入 Surface。泛型是因为单测造不出真的 Surface（JVM 上没有图形栈）。 */
    val inputSurface: S

    /** 立刻出一个 IDR。 */
    fun requestKeyframe() = Unit
}

/**
 * 「当前这个编码器实例与它的参数」的唯一持有者（纯 Kotlin，可 JVM 单测）。
 *
 * 为什么必须有一层替身：`MediaCodec` 在 JVM 单测里只有桩（所有方法返回默认值），
 * 直接测编码器等于测桩。把「什么时候该重建、重建的先后顺序」抽到这里以后，
 * 这两件事都能用假件断言，剩下真正碰 `MediaCodec` 的部分只剩机械的调用序列。
 *
 * **重建顺序不能反**：先开新编码器，让上层把 VirtualDisplay 改指到新 Surface，
 * 最后才释放旧的。反过来的话，系统会在这段时间里往一个已经释放的 BufferQueue 投帧
 * ——现场表现是花屏甚至进程崩溃，而不是任何一条可读的错误。
 */
internal class VideoCodecSlot<S>(private val open: (VideoFormatSpec) -> VideoCodecHandle<S>) {
    private var handle: VideoCodecHandle<S>? = null

    var spec: VideoFormatSpec? = null
        private set

    /** 打开过多少个编码器实例（只进日志与单测：重建次数就是「降规格生效」的证据）。 */
    var opens: Int = 0
        private set

    val current: VideoCodecHandle<S>? get() = handle

    /**
     * 让当前编码器等于 [next]。参数一致时**什么都不做**并返回 false
     * ——主控端每次重发 `session.config` 都重建一次编码器，画面会每隔几秒黑一下。
     *
     * @param onNewHandle 新实例就绪、旧实例还没释放时调用（上层在这里改指 VirtualDisplay）。
     */
    fun ensure(next: VideoFormatSpec, onNewHandle: (VideoCodecHandle<S>) -> Unit = {}): Boolean {
        if (handle != null && spec == next) return false
        // 先开新的：失败时抛出去，旧的仍在跑，状态保持完整（不能留下「旧的关了、新的没起来」）。
        val opened = open(next)
        val previous = handle
        handle = opened
        spec = next
        opens++
        try {
            onNewHandle(opened)
        } finally {
            previous?.close()
        }
        return true
    }

    fun close() {
        val closing = handle
        handle = null
        spec = null
        closing?.close()
    }
}
