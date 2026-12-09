package com.nycdesk.app.media

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 抖动缓冲（NYCD-154）：补静音而不是爆音、水位有上下限、迟到的帧不许回塞。
 *
 * 时间全部由用例给（不读系统时钟）：抖动缓冲的判据必须能按确定的时间轴钉死，
 * 靠 sleep 的用例在 CI 上只会时红时绿，然后被人删掉。
 */
class AudioJitterBufferTest {

    private fun frame(seq: Long, durationMs: Int = 21, marker: Short = seq.toShort()) =
        AudioJitterBuffer.Frame(seq, ShortArray(1024) { marker }, durationMs)

    private fun makeBuffer() = AudioJitterBuffer(targetMs = 80, minMs = 60, maxMs = 120)

    @Test
    fun `攒够目标水位才开始播放`() {
        val buffer = makeBuffer()
        val now = 1_000L
        // 42 ms 的音频还不够：一开始就播等于每一帧都在等网络。
        buffer.push(frame(0), now)
        buffer.push(frame(1), now)
        assertNull("42ms < 目标 80ms，还不该开始", buffer.poll(now))
        buffer.push(frame(2), now)
        buffer.push(frame(3), now)  // 84 ms
        assertNotNull("攒够了就该开始", buffer.poll(now))
        assertTrue(buffer.playing)
    }

    @Test
    fun `开始之后按帧时长匀速出帧`() {
        val buffer = makeBuffer()
        var now = 0L
        for (seq in 0 until 4) {
            buffer.push(frame(seq.toLong()), now)
        }
        assertNotNull(buffer.poll(now))
        // 同一时刻再要一帧：没到点，不许提前出（提前出就是音调抖动）
        assertNull(buffer.poll(now))
        now += 21
        assertNotNull(buffer.poll(now))
        now += 20
        assertNull(buffer.poll(now))
        now += 1
        assertNotNull(buffer.poll(now))
    }

    @Test
    fun `水位不足时丢包补静音而不是把后一帧提前`() {
        val buffer = makeBuffer()
        var now = 0L
        for (seq in 0 until 4) {
            buffer.push(frame(seq.toLong()), now)  // 84 ms，刚好够开始
        }
        assertNotNull(buffer.poll(now))            // 播 0 号，剩 63 ms
        now += 21
        assertNotNull(buffer.poll(now))            // 播 1 号，剩 42 ms
        now += 21
        assertNotNull(buffer.poll(now))            // 播 2 号，剩 21 ms（< minMs 60）
        val before = buffer.silenceFrames
        // 队列里还剩 3 号帧；4、5 两帧丢了，必须用静音补上（否则 6 号会被提前播）。
        buffer.push(frame(6), now)
        assertEquals("两帧的缺口补两帧静音", before + 2, buffer.silenceFrames)
        // 静音排在 3 号**之后**、6 号**之前**：一帧也不许被提前或推后。
        now += 21
        assertEquals("3 号照常播", 3.toShort(), buffer.poll(now)!![0])
        now += 21
        assertEquals("补出来的帧必须是静音", 0, buffer.poll(now)!!.count { it != 0.toShort() })
        now += 21
        assertEquals("补出来的帧必须是静音", 0, buffer.poll(now)!!.count { it != 0.toShort() })
        now += 21
        assertEquals("缺口之后的帧不许被提前", 6.toShort(), buffer.poll(now)!![0])
    }

    @Test
    fun `水位够时跳过缺口不插静音`() {
        val buffer = makeBuffer()
        val now = 0L
        for (seq in 0 until 4) {
            buffer.push(frame(seq.toLong()), now)  // 84 ms
        }
        assertNotNull(buffer.poll(now))            // 播 0 号，剩 63 ms > minMs
        val silenceBefore = buffer.silenceFrames
        // 期望序号已进到 4：4/5/6/7/8 五帧丢了（应含 4 不含 9）。
        buffer.push(frame(9), now)
        assertEquals("水位够时不插静音", silenceBefore, buffer.silenceFrames)
        assertEquals(5L, buffer.gapsSkipped)
    }

    @Test
    fun `重复或迟到的帧不许回塞`() {
        val buffer = makeBuffer()
        for (seq in 0 until 4) {
            buffer.push(frame(seq.toLong()), 0)
        }
        assertNotNull(buffer.poll(0))  // 期望序号前进到 1
        assertEquals(false, buffer.push(frame(0), 0))  // 已经播过的 0 号
        assertEquals(1L, buffer.lateDropped)
    }

    @Test
    fun `水位超过上限时丢最旧的帧，延迟不会永久累积`() {
        val buffer = makeBuffer()
        var seq = 0L
        for (index in 0 until 40) {
            buffer.push(frame(seq++), 0)
        }
        assertTrue("水位必须被夹在上限内，实际 ${buffer.jitterMs}", buffer.jitterMs <= 120)
        assertTrue("超出的部分要丢最旧的，实际 ${buffer.overflowDropped}", buffer.overflowDropped >= 30)
        // 丢的是**最旧的**，所以队列里留下的仍然是最新的那几帧，播放照常进行。
        assertNotNull(buffer.poll(0))
    }

    @Test
    fun `欠载时交静音而不是停写`() {
        val buffer = AudioJitterBuffer(targetMs = 40, minMs = 30, maxMs = 120)
        var now = 0L
        buffer.push(frame(0), now)
        buffer.push(frame(1), now)  // 42 ms >= 40 ms
        assertNotNull(buffer.poll(now))
        now += 21
        assertNotNull(buffer.poll(now))
        now += 21
        val silence = buffer.poll(now)
        assertNotNull("欠载也要交帧（静音），不许让播放时钟停住", silence)
        assertEquals(21 * AudioJitterBuffer.SAMPLE_RATE / 1000, silence!!.size)
    }

    @Test
    fun `交出的帧带序号而补的静音报负一`() {
        val buffer = AudioJitterBuffer(targetMs = 40, minMs = 30, maxMs = 120)
        val now = 0L
        buffer.push(frame(7), now)
        buffer.push(frame(8), now)
        assertEquals("还没出帧时必须是 -1，不许留着上一拍的序号", -1L, buffer.lastPolledSeq)
        assertNotNull(buffer.poll(now))
        assertEquals("交出的这一帧就是 push 进来的那一帧", 7L, buffer.lastPolledSeq)
        assertNotNull(buffer.poll(now + 21))
        assertEquals(8L, buffer.lastPolledSeq)
        // 欠载补静音：必须报 -1。报上一帧的序号会让延迟算到一个不存在的包上。
        assertNotNull(buffer.poll(now + 42))
        assertEquals("补的静音没有序号", -1L, buffer.lastPolledSeq)
    }
}
