package com.nycdesk.app.media

/**
 * 「新解码器必须先吃到一个 IDR」的闸门。
 *
 * 为什么需要它：MediaCodec 的 configure 会把 SPS/PPS 之外的一切清空，第一个输入如果是
 * delta 帧，它没有参考帧可依，出来的要么是绿块要么什么都没有 —— 而这条正是「画面丢失」
 * 修复之后的残余：surface 重建之后 `decoderSlot` 会新建解码器，此时队列里排着的下一帧
 * 大概率是 delta（真机实测 `first input queued: bytes=515 keyframe=false frameId=654`），
 * 于是新解码器一起来就在解一张不存在的画面，画面继续黑到下一个 IDR 为止。
 *
 * 为什么不向对端要一个 IDR：协议里 `session.keyframe_request` 存在，但 Android 侧还没有
 * 这条消息的生成物与发送入口（`protocol/gen` 的 Kotlin 输出里没有它），加它要动协议生成，
 * 超出本次改动的范围。被控端的 GOP 上限是 2s（`keyframe_interval` 60 @ 30fps），所以
 * 「丢 delta 直到 IDR」最多多黑 2s，且不需要任何协议改动。
 *
 * 为什么要有放弃阈值：如果对端某个版本从不产生 IDR，无条件等下去就是永黑。丢过
 * [maxSkip] 帧之后照旧喂进去 —— 退化成本次改动之前的行为（可能花屏，但不会比原来更坏）。
 *
 * 纯逻辑、不碰 android.*，JVM 单测可以逐条驱动（见 KeyframeGateTest）。
 */
class KeyframeGate(private val maxSkip: Int = DEFAULT_MAX_SKIP) {

    private var aligned = false
    private var dropped = 0

    /** 已经对齐到 IDR（之后的帧一律放行）。 */
    fun aligned(): Boolean = aligned

    /** 到本次对齐为止丢掉的帧数（对齐后不再增长）。 */
    fun dropped(): Int = dropped

    /**
     * 这一帧能不能喂给解码器。
     *
     * @return true = 喂；false = 丢掉，等 IDR。
     */
    fun allows(keyframe: Boolean): Boolean {
        if (aligned) {
            return true
        }
        if (!keyframe && dropped < maxSkip) {
            dropped++
            return false
        }
        aligned = true
        return true
    }

    companion object {
        /**
         * 30fps 下 4s。比 GOP 上限（2s）宽一档：分辨率切换的那一两拍可能错过 IDR 边界，
         * 但也不会真的等到一个永远不来的包。
         */
        const val DEFAULT_MAX_SKIP = 120
    }
}
