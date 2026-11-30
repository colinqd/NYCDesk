package com.nycdesk.app.session

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 断线文案的分类与口径。
 *
 * 覆盖意义：用户看到的处置建议错一次，就会跑去被控端重新取码——而真正的原因（宿主没了）
 * 原地不动。所以这里既钉分类，也钉「不再说配对码只能用一次」这条口径。
 */
class SessionDropNoticeTest {

    @Test
    fun `对端关闭被判成会话断开并给出原码重连的建议`() {
        val notice = SessionDropNotice.forSessionDrop("输入通道被对端关闭")
        assertEquals(SessionDropKind.PEER_CLOSED, notice.kind)
        assertEquals("会话已断开", notice.title)
        assertTrue("必须告诉用户可以直接用原码重连", notice.guidance.contains("原来的配对码"))
        assertFalse("不能再出现「只能用一次」这种过时口径", notice.guidance.contains("只能用一次"))
        assertTrue("一次性码的例外要说清楚", notice.guidance.contains("随机"))
    }

    @Test
    fun `socket reset 与 EOF 都算对端关闭`() {
        assertEquals(SessionDropKind.PEER_CLOSED, SessionDropNotice.classify("Connection reset by peer"))
        assertEquals(SessionDropKind.PEER_CLOSED, SessionDropNotice.classify("unexpected EOF"))
        assertEquals(SessionDropKind.PEER_CLOSED, SessionDropNotice.classify("Broken pipe"))
    }

    @Test
    fun `超时与网络不可达算网络中断`() {
        assertEquals(SessionDropKind.NETWORK, SessionDropNotice.classify("connect timed out"))
        assertEquals(SessionDropKind.NETWORK, SessionDropNotice.classify("Network is unreachable"))
        val notice = SessionDropNotice.forSessionDrop("read timeout")
        assertEquals(SessionDropKind.NETWORK, notice.kind)
        assertEquals("连接中断", notice.title)
    }

    @Test
    fun `码相关失败排在断线判定之前`() {
        // 真实消息形如「配对失败 [PAIR_CODE_INVALID] 码不存在」——里面没有 closed，
        // 但反过来若服务端在消息里带上别的词，也要先按码判。
        assertEquals(
            SessionDropKind.CODE_INVALID,
            SessionDropNotice.classify("配对失败 [PAIR_CODE_INVALID] 配对码无效"),
        )
        assertEquals(
            SessionDropKind.CODE_EXPIRED,
            SessionDropNotice.classify("配对失败 [PAIR_CODE_EXPIRED] 已过期"),
        )
        // 自设码被别人占着：对主控端来说就是「这个码现在连不上」。
        assertEquals(
            SessionDropKind.CODE_INVALID,
            SessionDropNotice.classify("配对失败 [PAIR_CODE_TAKEN] 码已被另一台在线设备使用"),
        )
    }

    @Test
    fun `连接阶段的两条码文案分别说清随机码与自设码`() {
        val invalid = SessionDropNotice.forConnectFailure("配对失败 [PAIR_CODE_INVALID]")
        assertEquals("配对码无效", invalid.title)
        assertTrue(invalid.guidance.contains("自设配对码是长期有效"))
        assertFalse(invalid.guidance.contains("只能用一次"))

        val expired = SessionDropNotice.forConnectFailure("配对失败 [PAIR_CODE_EXPIRED]")
        assertEquals("配对码已过期", expired.title)
        assertTrue("要说清随机码有 TTL", expired.guidance.contains("10 分钟"))
        assertTrue("并且自设码不受影响", expired.guidance.contains("不会过期"))
    }

    @Test
    fun `认不出来的原因不猜处置`() {
        val notice = SessionDropNotice.forSessionDrop("有点奇怪的问题")
        assertEquals(SessionDropKind.PEER_CLOSED, notice.kind)
        assertTrue("拿不到证据时只陈述发生了什么", notice.guidance.contains("被控端断开了这条会话"))

        val failure = SessionDropNotice.forConnectFailure(null)
        assertEquals(SessionDropKind.UNKNOWN, failure.kind)
    }
}
