package com.nycdesk.app.media

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 摄像头播放面：**帧只交给当前绑着的那一个解码器**，与任何页面/窗口的可见性无关（NYCD-263）。
 *
 * 用户 2026-12-14：「现在的播放画面位于控制页面的文件按钮下面…需要删除。」—— 改前控制页上
 * 那块预览是第二个播放面，帧分发却按「画面层小窗是否可见」来判，于是用户停在控制页时，
 * 屏幕上的那块面永远等不到帧。这三条用例钉住修好之后的判据：帧到 → 交付计数 +1 → 假解码器
 * 真的收到了那一帧；换 Surface 之后只交给新的那一块；Surface 销毁之后不再交付。
 */
class CameraPlaybackTest {

    private class FakeSink : FrameSink {
        val frames = mutableListOf<VideoFrameAssembler.CompleteFrame>()

        override fun submit(frame: VideoFrameAssembler.CompleteFrame) {
            frames += frame
        }
    }

    private val closed = mutableListOf<FakeSink>()
    private val playback = CameraPlayback(DecoderSlot<FakeSink> { closed += it })

    private fun frame(id: Long): VideoFrameAssembler.CompleteFrame =
        VideoFrameAssembler.CompleteFrame(
            frameId = id,
            timestampMs = id,
            displayId = 0,
            keyframe = id == 1L,
            annexB = byteArrayOf(0, 0, 0, 1),
            streamId = 1,
        )

    @Test
    fun firstFrameAfterBindReachesTheOnlyPlaybackSurface() {
        val surface = Any()
        val sink = FakeSink()
        assertTrue("第一次绑 Surface 必须建解码器", playback.onSurfaceReady(surface) { sink })
        assertTrue("没有解码器时不该报告「有」", playback.hasDecoder())

        playback.submit(frame(1))

        assertEquals("这一帧必须真的交给了解码器", 1, sink.frames.size)
        assertEquals("交付计数必须 +1", 1L, playback.framesDelivered)
        assertEquals("收到的整帧数也要记", 1L, playback.framesIn)
    }

    @Test
    fun framesBeforeAnyDecoderAreDroppedWithATrace() {
        playback.submit(frame(1))
        playback.submit(frame(2))

        assertEquals("没有解码器时帧只能丢", 0L, playback.framesDelivered)
        assertEquals("但「到了几帧」必须留痕，否则没画面无从归因", 2L, playback.framesIn)
        assertFalse(playback.hasDecoder())
    }

    @Test
    fun rebindMovesDeliveryToTheNewSurfaceOnly() {
        val first = FakeSink()
        val second = FakeSink()
        playback.onSurfaceReady(Any()) { first }
        playback.submit(frame(1))
        playback.onSurfaceReady(Any()) { second }
        playback.submit(frame(2))

        assertEquals("旧 Surface 的解码器只该收到换绑前的那一帧", 1, first.frames.size)
        assertEquals("换绑之后的帧只交给新解码器", 1, second.frames.size)
        assertEquals("旧解码器必须被关掉，不许两个同时吃帧", listOf(first), closed)
        assertEquals(2L, playback.framesDelivered)
    }

    @Test
    fun surfaceGoneStopsDelivery() {
        val surface = Any()
        val sink = FakeSink()
        playback.onSurfaceReady(surface) { sink }
        playback.onSurfaceGone(surface)
        playback.submit(frame(1))

        assertTrue("Surface 销毁后解码器必须拆掉", closed.contains(sink))
        assertEquals("拆掉之后不许再把帧塞给它", 0, sink.frames.size)
        assertEquals(0L, playback.framesDelivered)
        assertEquals(1L, playback.framesIn)
    }
}
