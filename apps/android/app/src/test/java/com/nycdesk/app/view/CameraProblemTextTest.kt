package com.nycdesk.app.view

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 「摄像头没有画面」那句话（NYCD-198）：四条原因各说各的，抬头统一。
 *
 * 这批的教训是「没有画面」四个字什么都说明不了 —— 用例钉住的是**冒号后面那半句**
 * 能不能把下一跳的处置指向唯一方向。
 */
class CameraProblemTextTest {

    @Test
    fun `没有解码器时说 Surface 没就绪而不是说对端没发`() {
        val text = CameraProblemText.reason(hasDecoder = false, framesSeen = 0)
        assertTrue(text.startsWith(CameraProblemText.PREFIX))
        assertEquals(CameraProblemText.PREFIX + CameraProblemText.NO_SURFACE_REASON, text)
    }

    @Test
    fun `有解码器但装配器一帧都没交出时说对端没发`() {
        val text = CameraProblemText.reason(hasDecoder = true, framesSeen = 0)
        assertEquals(CameraProblemText.PREFIX + CameraProblemText.NO_FRAMES_REASON, text)
    }

    @Test
    fun `帧到了却解不出来时必须带上帧数`() {
        // 2026-12-09 的真实现场：assembled_frames 一路涨，画面不动。
        val text = CameraProblemText.reason(hasDecoder = true, framesSeen = 1764)
        assertEquals(
            CameraProblemText.PREFIX +
                String.format(CameraProblemText.NOT_DECODABLE_REASON, 1764L),
            text,
        )
        assertTrue("要说清「收到了」，否则会有人去查网络", text.contains("1764"))
        assertTrue(text.contains("关键帧"))
    }

    @Test
    fun `解码器报错优先于其它判断并原样带上原因`() {
        val text = CameraProblemText.reason(
            hasDecoder = true,
            framesSeen = 30,
            decoderError = "OMX.qcom.video.decoder.avc 不支持 640x480",
        )
        assertEquals(
            CameraProblemText.PREFIX + "解码器报错（OMX.qcom.video.decoder.avc 不支持 640x480）",
            text,
        )
        // 空白错误不当成有错误：那会让真实原因被一句空括号顶掉。
        assertEquals(
            CameraProblemText.PREFIX + String.format(
                CameraProblemText.NOT_DECODABLE_REASON, 30L,
            ),
            CameraProblemText.reason(hasDecoder = true, framesSeen = 30, decoderError = "   "),
        )
    }
}
