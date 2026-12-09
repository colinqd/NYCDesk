package com.nycdesk.app.media

/**
 * 「点了声音却听不到」的判据（纯 Kotlin，JVM 单测钉死）。
 *
 * 用户 2026-12-09 的原话只有一句「点击声音后，听不到声音」—— 而静默不出声有**三种完全不同的
 * 成因**，处置也完全不同：
 *
 *  1. 一个包都没收到：对端没在采、或通道被画面挤满（去查被控端授权/网络）；
 *  2. 收到了包但一帧都没播出去：解码器或音频输出被系统拒了（去看那一句原因）；
 *  3. 播过一阵又停了：解码线程死了或路由被别的 App 抢走（重新开关一次）。
 *
 * 三件事在界面上原本长得一模一样（都是「没声音」），所以这一版把「哪一跳没数据」变成一句
 * 能照着做的话。判据放在这里而不是 Activity 里，是因为它必须能被单测按确定的时间轴驱动 ——
 * 真机上「等 4 秒看有没有声音」不可重复。
 *
 * 为什么要 grace：音频从 `audio_state` 到第一帧 PCM 要经过「起解码器 → 攒 80 ms 抖动水位」，
 * 这几百毫秒里报错就是误报，而误报会训练用户忽略提示。
 */
class AudioPlaybackWatch(
    private val graceMs: Long = 4000,
    private val stallMs: Long = 3000,
) {

    private var lastPlayed: Long = -1
    private var lastProgressMs: Long = 0

    /** 新一轮播放（重新开关/换设备）：所有计时归零，上一轮的问题不许留在界面上。 */
    fun reset() {
        lastPlayed = -1
        lastProgressMs = 0
    }

    /**
     * 每秒调一次。
     *
     * @param nowMs 单调时钟（`SystemClock.elapsedRealtime()`）
     * @param startedAtMs 这一轮开始播放的时刻（0 = 还没开始，返回 null）
     * @param packets 解码线程收到的包数
     * @param framesPlayed 真正写进音频设备的帧数
     * @param lastError 解码/播放线程留下的原因（null = 没有）
     * @return 要给用户看的那一句；null = 现在没有问题
     */
    fun evaluate(
        nowMs: Long,
        startedAtMs: Long,
        packets: Long,
        framesPlayed: Long,
        lastError: String?,
    ): String? {
        if (startedAtMs <= 0L) {
            reset()
            return null
        }
        val elapsed = nowMs - startedAtMs
        if (elapsed < graceMs) {
            return null
        }
        if (packets <= 0L) {
            return "被控端说麦克风已开，但本机一个音频包都没收到（通道可能被画面挤满，或对端没在采集）"
        }
        if (framesPlayed <= 0L) {
            val why = if (lastError.isNullOrEmpty()) "解码器或音频输出没有启动" else lastError
            return "收到 $packets 个音频包，但一帧都没播出去：$why"
        }
        // 有进展就重新计时；没进展超过 stallMs 才判「停住了」—— 抖动水位短暂欠载是正常的。
        if (framesPlayed > lastPlayed) {
            lastPlayed = framesPlayed
            lastProgressMs = nowMs
            return null
        }
        if (lastProgressMs == 0L) {
            lastProgressMs = nowMs
            return null
        }
        if (nowMs - lastProgressMs >= stallMs) {
            return "声音停了 ${(nowMs - lastProgressMs) / 1000} 秒（解码器或音频输出没有继续，重新开关一次）"
        }
        return null
    }
}
