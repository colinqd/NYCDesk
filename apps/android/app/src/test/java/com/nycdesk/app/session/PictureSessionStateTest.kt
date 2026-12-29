package com.nycdesk.app.session

import com.nycdesk.app.session.state.*
import org.junit.Assert.*
import org.junit.Test

/**
 * 画面页解码器/光标通道声明状态（NYCD-344 观察 1）。
 *
 * 现场：宿主重启 → 会话断开（sessionDropped）→ 自动重连 → 进画面时 `pictureDecoderStarted`
 * 还是 true，`startVideoDecoder()` 被跳过 → 不发 `cursor_shape_request(0)` → 宿主光标通道
 * 不激活、手机无 `cursor_rx`。这些用例钉住「断开复位 + 重连自动恢复画面 + 重新起解码器」。
 */
class PictureSessionStateTest {
    private fun live(): PictureSessionState = PictureSessionState().apply { onSessionReady() }

    @Test
    fun `首次进画面起解码器，同一会话再进不重建`() {
        val state = live()
        assertTrue("第一次进画面必须起解码器（含光标通道声明）", state.enterPicture())
        assertTrue(state.decoderStarted)
        assertFalse("同一会话退出再进不重建解码器", state.enterPicture())
    }

    @Test
    fun `会话断开复位解码器：重连后进画面必须重新起解码器`() {
        val state = live()
        state.enterPicture()
        state.onSessionDropped(inPictureUi = false)
        assertFalse("断开后解码器状态必须复位", state.decoderStarted)
        assertFalse("断开时在控制页，重连不自动进画面", state.onSessionReady())
        assertTrue("重连后点远程桌面必须重新起解码器（发光标通道声明）", state.enterPicture())
    }

    @Test
    fun `断开时在画面页：重连落地自动恢复画面并重新起解码器`() {
        val state = live()
        state.enterPicture()
        state.onSessionDropped(inPictureUi = true)
        assertFalse(state.decoderStarted)
        assertTrue("断开时在画面页，重连落地必须自动恢复画面", state.onSessionReady())
        assertTrue("自动恢复画面必须重新起解码器", state.enterPicture())
        assertFalse("恢复意图只消费一次", state.onSessionReady())
    }

    @Test
    fun `用户主动断开不自动恢复画面`() {
        val state = live()
        state.enterPicture()
        state.onUserDisconnected()
        assertFalse(state.decoderStarted)
        assertFalse("用户主动断开后下一次连接按 COL-267 落在控制页", state.onSessionReady())
        assertTrue("用户点远程桌面才起解码器", state.enterPicture())
    }

    @Test
    fun `断线重放不冲掉第一次记下的恢复意图`() {
        val state = live()
        state.enterPicture()
        state.onSessionDropped(inPictureUi = true)
        // 回前台时 SessionLifecycle 会重放一次 SessionDropped；此时界面可能已不在画面页。
        state.onSessionDropped(inPictureUi = false)
        assertTrue("第一次断开记下的恢复意图不能被重放冲掉", state.onSessionReady())
    }

    @Test
    fun `退出画面回控制页：同一会话不拆解码器，断开后不自动恢复`() {
        val state = live()
        state.enterPicture()
        state.leavePicture()
        assertTrue("退出画面不拆同一会话的解码器", state.decoderStarted)
        state.onSessionDropped(inPictureUi = false)
        assertFalse(state.onSessionReady())
        assertTrue(state.enterPicture())
    }
}
