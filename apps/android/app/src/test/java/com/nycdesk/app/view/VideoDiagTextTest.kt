package com.nycdesk.app.view

import com.nycdesk.app.media.VideoSize
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * PARTIAL 占位诊断文案的单测。
 *
 * 覆盖意义：这段文案是「用户看不到画面时唯一的读数」，格式一旦错位（行数变了、
 * 错误被截断、尺寸丢了），现场就分不清「帧没到 / 解码器没起来 / 解码器报错」。
 * 三类原因对应三种修法，所以这里把每一类都钉死。
 */
class VideoDiagTextTest {

    private fun snapshot(
        frameCount: Int = 0,
        firstFrameRendered: Boolean = false,
        droppedTimeout: Int = 0,
        droppedMismatch: Int = 0,
        droppedStream: Int = 0,
        droppedOverflow: Int = 0,
        decoderStarted: Boolean = false,
        size: VideoSize? = null,
        error: String? = null,
    ) = VideoDiagSnapshot(
        frameCount = frameCount,
        firstFrameRendered = firstFrameRendered,
        droppedTimeout = droppedTimeout,
        droppedMismatch = droppedMismatch,
        droppedStream = droppedStream,
        droppedOverflow = droppedOverflow,
        decoderStarted = decoderStarted,
        size = size,
        error = error,
    )

    @Test
    fun `未连接时就是原文三行都不带读数`() {
        assertEquals(
            "PARTIAL：等待远端 H.264 画面\n（收到完整帧并解码上屏后自动撤掉此提示）",
            videoPlaceholderText(null),
        )
    }

    @Test
    fun `一帧没到且解码器没起来时读数为零`() {
        val text = videoPlaceholderText(snapshot())
        val lines = text.lines()
        assertEquals(4, lines.size)
        assertEquals("PARTIAL：等待远端 H.264 画面", lines[0])
        assertEquals("（收到完整帧并解码上屏后自动撤掉此提示）", lines[1])
        assertEquals("收帧 0 · 首帧=无 · drop 超时=0 错片=0 流=0 溢出=0", lines[2])
        assertEquals("解码器: 未启动", lines[3])
    }

    @Test
    fun `收帧在涨且首帧已上屏时如实标出有`() {
        val text = videoPlaceholderText(
            snapshot(frameCount = 137, firstFrameRendered = true, droppedTimeout = 12, droppedMismatch = 3),
        )
        assertTrue(text.contains("收帧 137 · 首帧=有 · drop 超时=12 错片=3 流=0 溢出=0"))
    }

    @Test
    fun `解码器已启动时显示真实尺寸`() {
        val text = videoPlaceholderText(
            snapshot(decoderStarted = true, size = VideoSize(1920, 1080)),
        )
        assertTrue(text.endsWith("解码器: 已启动 1920×1080"))
    }

    @Test
    fun `解码器已启动但尺寸没上报时写未上报`() {
        val text = videoPlaceholderText(snapshot(decoderStarted = true))
        assertTrue(text.endsWith("解码器: 已启动 未上报"))
    }

    @Test
    fun `解码器报错时显示错误原文且优先于已启动`() {
        val message = "解码器异常：OMX.qcom.video.decoder.avc 不支持的 profile"
        val text = videoPlaceholderText(
            snapshot(decoderStarted = true, size = VideoSize(1920, 1080), error = message),
        )
        assertTrue(text.endsWith("解码器: 错误: $message"))
        assertFalse(text.contains("已启动"))
    }

    @Test
    fun `长错误原文不截断`() {
        val message = "MediaCodec 报错：" + "x".repeat(200)
        val text = videoPlaceholderText(snapshot(error = message))
        assertTrue(text.contains(message))
    }
}
