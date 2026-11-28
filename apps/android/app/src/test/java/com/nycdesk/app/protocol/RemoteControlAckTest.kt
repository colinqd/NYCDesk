package com.nycdesk.app.protocol

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 会话控制的线上口径（schema_rev 12）。
 *
 * 这套用例守的是「两端对同一条字节的解释必须一样」：字段名、必填项、以及
 * **请求与应答的判别**（`action` 指名族，`ok` 是否出现区分方向）。
 * 判错的后果不是一条消息读不出，而是把对端的请求当成 ack 吃进来，然后两端互刷错误。
 */
class RemoteControlAckTest {

    @Test
    fun lockScreen_wireHasActionAndSeq() {
        val root = Json.parse(Msg.lockScreen(7L)) as Map<*, *>
        // 裸 JSON，没有 {id,body} 信封（会话通道与 session.input 同一条）。
        assertNull(root["id"])
        assertNull(root["body"])
        assertEquals("LockScreen", root.str("action"))
        assertEquals(7L, root.long("seq"))
        // 请求不带 ok：ok 是应答侧的判别键（native 侧 IsLockScreenJson 用同一判据）。
        assertFalse(root.containsKey("ok"))
    }

    @Test
    fun privacyScreen_wireCarriesEnabled() {
        val on = Json.parse(Msg.privacyScreen(9L, true)) as Map<*, *>
        assertEquals("PrivacyScreen", on.str("action"))
        assertEquals(9L, on.long("seq"))
        assertEquals(true, on["enabled"])

        val off = Json.parse(Msg.privacyScreen(10L, false)) as Map<*, *>
        assertEquals(false, off["enabled"])
    }

    @Test
    fun parsesLockAck() {
        val inbound = RemoteControlInbound.parse(
            """{"action":"LockScreen","seq":3,"ok":false,"lock_error":5,"error_code":"INTERNAL","message":"LockWorkStation failed"}""",
        )
        val ack = (inbound as RemoteControlInbound.Ack).ack as SessionControlAck.LockScreen
        assertEquals(3L, ack.seq)
        assertFalse(ack.ok)
        assertEquals(5L, ack.lockError)
        assertEquals("INTERNAL", ack.errorCode)
    }

    @Test
    fun parsesPrivacyAckDegraded() {
        val inbound = RemoteControlInbound.parse(
            """{"action":"PrivacyScreen","seq":4,"ok":true,"enabled":true,"capture_excluded":false}""",
        )
        val ack = (inbound as RemoteControlInbound.Ack).ack as SessionControlAck.PrivacyScreen
        assertTrue(ack.ok)
        assertTrue(ack.enabled)
        // 降级：遮罩在，但没能从捕获里排除 —— 界面必须报「远端也会黑」。
        assertFalse(ack.captureExcluded)
        assertEquals("", ack.errorCode)
    }

    @Test
    fun privacyAckWithoutCaptureExcludedDefaultsToDegraded() {
        // 缺字段按 false（= 降级）处理：宁可显示降级，也不要假装远端画面没事。
        val inbound = RemoteControlInbound.parse(
            """{"action":"PrivacyScreen","seq":4,"ok":true,"enabled":true}""",
        )!!
        val ack = (inbound as RemoteControlInbound.Ack).ack as SessionControlAck.PrivacyScreen
        assertFalse(ack.captureExcluded)
    }

    @Test
    fun parsesSessionErrorForVersionSkew() {
        val inbound = RemoteControlInbound.parse(
            """{"code":"VERSION_UNSUPPORTED","message":"unsupported session message","fatal":false}""",
        )
        val error = (inbound as RemoteControlInbound.PeerError).error
        assertEquals("VERSION_UNSUPPORTED", error.code)
        assertFalse(error.fatal)
    }

    @Test
    fun ignoresUnrelatedFrames() {
        // 输入回显、统计、以及**我们自己的请求**都不是控制 inbound：
        // 前者每一帧都过一遍解析是白烧 CPU，后者更危险（把自己的请求当成 ack）。
        assertNull(RemoteControlInbound.parse("""{"kind":"MouseMove","seq":1,"x_norm":100}"""))
        assertNull(RemoteControlInbound.parse("""{"applied":1,"rejected":0}"""))
        assertNull(RemoteControlInbound.parse("""{"action":"PrivacyScreen","seq":5,"enabled":true}"""))
        assertNull(RemoteControlInbound.parse("不是 JSON"))
        assertNull(RemoteControlInbound.parse(""))
    }

    @Test
    fun unknownActionIsNotAnAck() {
        // 未来版本可能加新 action：认不出就当无关帧，绝不猜成锁屏/隐私屏。
        assertNull(RemoteControlInbound.parse("""{"action":"Reboot","seq":1,"ok":true}"""))
    }
}
