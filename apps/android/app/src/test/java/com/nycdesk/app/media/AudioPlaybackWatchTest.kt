package com.nycdesk.app.media

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 「点了声音却听不到」的判据（2026-12-09 用户现场：点击声音后听不到声音）。
 *
 * 守的是：**静默不出声的三种成因必须给出三句不同的话**。改前它们全都是「没声音」——
 * 用户只能反复点开关，而三种情况的下一步完全不同（查对端授权 / 查解码器 / 重新开关）。
 *
 * 怎么让它红：把 `if (packets <= 0L)` 那段删掉 →「一个包都没收到」那条变成 null，断言红；
 * 把 `graceMs` 默认值改成 0 →「宽限期内不报错」那条红；把 `nowMs - lastProgressMs >= stallMs`
 * 改成 `>` 且 stallMs 调成 3001 →「停住」那条在 3000ms 上不触发，红。
 */
class AudioPlaybackWatchTest {

    private val start = 1_000L

    @Test
    fun `刚开始的几秒不报错——起解码器与攒抖动水位要时间`() {
        val watch = AudioPlaybackWatch(graceMs = 4000, stallMs = 3000)
        assertNull(watch.evaluate(start + 100, start, packets = 0, framesPlayed = 0, lastError = null))
        assertNull(watch.evaluate(start + 3999, start, packets = 0, framesPlayed = 0, lastError = null))
    }

    @Test
    fun `一个包都没收到——指向通道或对端，而不是解码器`() {
        val watch = AudioPlaybackWatch()
        val text = watch.evaluate(start + 5000, start, packets = 0, framesPlayed = 0, lastError = null)
        assertNotNull("开着却一个包都没到，必须说出来", text)
        assertTrue("要说「没收到包」：$text", text!!.contains("一个音频包都没收到"))
        assertTrue("要给出可执行的方向：$text", text.contains("通道") || text.contains("对端"))
    }

    @Test
    fun `收到包但一帧没播——带上解码器或音频输出的原因`() {
        val watch = AudioPlaybackWatch()
        val withReason = watch.evaluate(
            start + 5000, start, packets = 120, framesPlayed = 0,
            lastError = "AudioTrack init failed",
        )
        assertNotNull(withReason)
        assertTrue("要把包数说清楚：$withReason", withReason!!.contains("120"))
        assertTrue("要带出真实原因：$withReason", withReason.contains("AudioTrack init failed"))

        val noReason = AudioPlaybackWatch().evaluate(start + 5000, start, 120, 0, null)
        assertTrue("没有原因也要有一句：$noReason", noReason!!.contains("一帧都没播出去"))
    }

    @Test
    fun `在播的时候不说话`() {
        val watch = AudioPlaybackWatch()
        var played = 0L
        for (second in 0..10) {
            played += 48
            assertNull(
                "有进展就不许报错（第 $second 秒）",
                watch.evaluate(start + second * 1000L, start, packets = played, framesPlayed = played, lastError = null),
            )
        }
    }

    @Test
    fun `播过一阵又停了——按「停了多久」报，而不是永远沉默`() {
        val watch = AudioPlaybackWatch(graceMs = 1000, stallMs = 3000)
        // 前 2 秒有进展。
        assertNull(watch.evaluate(start + 1000, start, 48, 48, null))
        assertNull(watch.evaluate(start + 2000, start, 96, 96, null))
        // 之后帧数不动了（解码线程死了/路由被抢）。
        assertNull("刚停一下不算问题", watch.evaluate(start + 3000, start, 144, 96, null))
        val text = watch.evaluate(start + 6000, start, 200, 96, null)
        assertNotNull("停了 4 秒还不说就是静默失败", text)
        assertTrue("要说明停了几秒：$text", text!!.contains("停"))
        assertTrue("要给出下一步：$text", text.contains("重新开关"))
    }

    @Test
    fun `没在播的时候什么都不说，且把上一轮的计时清掉`() {
        val watch = AudioPlaybackWatch()
        assertNull(watch.evaluate(start + 9000, 0L, 999, 999, null))
        // 清过之后重新开始：宽限期重新算，不许沿用上一轮的时间轴。
        assertNull(watch.evaluate(start + 9100, start + 9000, 0, 0, null))
    }
}
