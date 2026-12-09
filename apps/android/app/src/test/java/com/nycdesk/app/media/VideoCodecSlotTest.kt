package com.nycdesk.app.media

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * [VideoCodecSlot] 的单测：**这就是「`updateQuality` 真的重建编码器」那条需求的判据**。
 *
 * `MediaCodec` 在 JVM 上只有桩，所以「降规格生效」只能通过两件事证明：
 *   1. 参数变了 → 真的关掉旧实例、打开新实例（不是改个字段就算数）；
 *   2. 参数没变 → **一个实例都不打开**（主控端每次重发 CONFIG 都重建，画面每几秒黑一下）。
 * 另外钉住顺序：新编码器的 Surface 先交出去，旧实例才释放。反过来的话系统会往
 * 已释放的 BufferQueue 投帧——花屏或崩溃，没有任何一条可读的错误。
 */
class VideoCodecSlotTest {

    private class FakeCodec(
        override val spec: VideoFormatSpec,
        val id: Int,
        private val events: MutableList<String>,
    ) : VideoCodecHandle<String> {
        override val inputSurface: String = "surface-$id"
        var closed = false
            private set
        var keyframes = 0
            private set

        override fun requestKeyframe() {
            keyframes++
        }

        override fun close() {
            closed = true
            events += "close-$id"
        }
    }

    private class Factory(private val events: MutableList<String>) {
        var created = 0
        var failOnFps: Int? = null

        fun open(spec: VideoFormatSpec): VideoCodecHandle<String> {
            if (spec.fps == failOnFps) throw IllegalStateException("configure 失败")
            created++
            events += "open-$created"
            return FakeCodec(spec, created, events)
        }
    }

    private val base = VideoFormatSpecs.forQuality(VideoSize(1280, 720), VideoQuality(1280, 30, 4000))

    @Test
    fun opensOnceForTheInitialSpec() {
        val events = mutableListOf<String>()
        val factory = Factory(events)
        val slot = VideoCodecSlot<String>(factory::open)

        assertTrue(slot.ensure(base) { events += "use-${it.inputSurface}" })
        assertEquals(1, slot.opens)
        assertEquals(base, slot.spec)
        assertEquals(listOf("open-1", "use-surface-1"), events)
    }

    @Test
    fun identicalSpecDoesNotRebuild() {
        val events = mutableListOf<String>()
        val slot = VideoCodecSlot<String>(Factory(events)::open)

        slot.ensure(base)
        assertFalse(slot.ensure(base))
        assertEquals(1, slot.opens)
        assertEquals(1, events.count { it.startsWith("open-") })
    }

    @Test
    fun bitrateOnlyChangeRebuildsTheEncoder() {
        // 只改码率也必须重建：PARAMETER_KEY_VIDEO_BITRATE 在部分设备上只是提示（静默忽略），
        // 那正是「假装接受」的样子。重建是唯一一条总生效的路。
        val events = mutableListOf<String>()
        val slot = VideoCodecSlot<String>(Factory(events)::open)
        slot.ensure(base)

        val lower = VideoFormatSpecs.forQuality(VideoSize(1280, 720), VideoQuality(1280, 30, 1500))
        assertTrue(slot.ensure(lower))
        assertEquals(2, slot.opens)
        assertEquals(lower, slot.spec)
    }

    @Test
    fun newSurfaceIsHandedOverBeforeTheOldCodecIsReleased() {
        val events = mutableListOf<String>()
        val slot = VideoCodecSlot<String>(Factory(events)::open)
        slot.ensure(base) { events += "use-${it.inputSurface}" }
        events.clear()

        val smaller = VideoFormatSpecs.forQuality(VideoSize(960, 540), VideoQuality(960, 30, 4000))
        slot.ensure(smaller) { events += "use-${it.inputSurface}" }

        assertEquals(listOf("open-2", "use-surface-2", "close-1"), events)
    }

    @Test
    fun closeReleasesTheCurrentCodec() {
        val events = mutableListOf<String>()
        val slot = VideoCodecSlot<String>(Factory(events)::open)
        slot.ensure(base)

        slot.close()
        assertEquals(listOf("open-1", "close-1"), events)
        assertNull(slot.spec)
        assertNull(slot.current)

        slot.close()
        assertEquals(2, events.size)
    }

    @Test(expected = IllegalStateException::class)
    fun failedRebuildKeepsTheRunningCodec() {
        val events = mutableListOf<String>()
        val factory = Factory(events)
        val slot = VideoCodecSlot<String>(factory::open)
        slot.ensure(base)
        val running = slot.current

        factory.failOnFps = 15
        try {
            slot.ensure(VideoFormatSpecs.forQuality(VideoSize(1280, 720), VideoQuality(1280, 15, 4000)))
        } finally {
            // 旧的还在跑、也没被关：不能留下「旧的关了、新的没起来」这种半截状态。
            assertSame(running, slot.current)
            assertEquals(base, slot.spec)
            assertEquals(1, slot.opens)
            assertEquals(listOf("open-1"), events)
        }
    }

    @Test
    fun deviceStyleResolutionSwapRebuilds() {
        // 旋转：编码尺寸从 864×1920 变 1920×864，必须重建（不是改个字段）。
        val events = mutableListOf<String>()
        val slot = VideoCodecSlot<String>(Factory(events)::open)
        val portrait = VideoFormatSpecs.forQuality(VideoSize(864, 1920), VideoQuality())
        val landscape = VideoFormatSpecs.forQuality(VideoSize(1920, 864), VideoQuality())

        slot.ensure(portrait)
        assertTrue(slot.ensure(landscape))
        assertEquals(2, slot.opens)
        assertEquals(1920, slot.spec?.width)
        assertEquals(864, slot.spec?.height)
    }
}
