package com.nycdesk.app.protocol

import org.junit.Assert.*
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
        assertEquals("默认带 block_input=true", true, on["block_input"])

        val off = Json.parse(Msg.privacyScreen(10L, false)) as Map<*, *>
        assertEquals(false, off["enabled"])
        assertEquals(true, off["block_input"])

        val unblocked = Json.parse(Msg.privacyScreen(11L, true, blockInput = false)) as Map<*, *>
        assertEquals(false, unblocked["block_input"])
    }

    @Test
    fun parsesCameraListByCamerasKey() {
        // F3：被控端**自己的**摄像头授权（schema_rev 21）。协议里 Denied 有两种成因，
        // 唯一能分开它们的如实上报就是这条 allowed。
        val allowed = RemoteControlInbound.parse(
            """{"allowed":true,"cameras":[{"camera_id":"cam-1","name":"HD Webcam"}]}""",
        ) as RemoteControlInbound.CameraList
        assertTrue(allowed.allowed)

        // 缺 allowed 按 schema 缺省（false = 拒绝）。
        val denied = RemoteControlInbound.parse("""{"allowed":false,"cameras":[]}""")
            as RemoteControlInbound.CameraList
        assertFalse(denied.allowed)

        // audio_list 带的是 devices，不是 cameras：不许被当成摄像头授权表。
        assertNull(
            RemoteControlInbound.parse("""{"allowed":true,"devices":[{"audio_id":"mic-1"}]}"""),
        )
        // 只有 allowed 的陌生帧也不认：判据是设备表，不是那个布尔。
        assertNull(RemoteControlInbound.parse("""{"allowed":true}"""))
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
    fun privacyAckInputBlockedReflectsHost() {
        val blocked = RemoteControlInbound.parse(
            """{"action":"PrivacyScreen","seq":4,"ok":true,"enabled":true,"capture_excluded":true,"input_blocked":true}""",
        )!!
        val ack = (blocked as RemoteControlInbound.Ack).ack as SessionControlAck.PrivacyScreen
        assertTrue(ack.captureExcluded)
        assertTrue(ack.inputBlocked)

        // 缺字段按 false（= 未能拦截）处理：界面不能假装本地键鼠已禁用。
        val missing = RemoteControlInbound.parse(
            """{"action":"PrivacyScreen","seq":4,"ok":true,"enabled":true}""",
        )!!
        assertFalse(((missing as RemoteControlInbound.Ack).ack as SessionControlAck.PrivacyScreen).inputBlocked)
    }

    @Test
    fun parsesLockShareStateByAction() {
        // schema_rev 32：锁屏画面共享的状态。判别键是 action，不是 state 取值 ——
        // camera_state 也带 state，靠取值不相交来分迟早会撞。
        val inbound = RemoteControlInbound.parse(
            """{"action":"LockShareState","seq":5,"state":"Failed","reason":"ServiceBusy","message":"解锁服务忙"}""",
        )
        val state = inbound as RemoteControlInbound.LockShareState
        assertEquals(5L, state.seq)
        assertEquals("Failed", state.state)
        assertEquals("ServiceBusy", state.reason)
        assertEquals("解锁服务忙", state.message)

        // 三个状态都能落进同一种入站类型。
        for (wire in listOf("Stopped", "Sharing", "Failed")) {
            val parsed = RemoteControlInbound.parse(
                """{"action":"LockShareState","seq":6,"state":"$wire","reason":"Ok"}""",
            )
            assertTrue(parsed is RemoteControlInbound.LockShareState)
        }
    }

    @Test
    fun lockShareStateUnknownReasonOrStateIsIgnored() {
        // 未知取值一律当无关帧：猜成 Sharing 会让界面在真黑屏时显示「可以输入」，
        // 猜成 Ok 会把一条失败画成共享成功。
        assertNull(
            RemoteControlInbound.parse(
                """{"action":"LockShareState","seq":1,"state":"Failed","reason":"Exploded"}""",
            ),
        )
        assertNull(
            RemoteControlInbound.parse(
                """{"action":"LockShareState","seq":1,"state":"Someday","reason":"Ok"}""",
            ),
        )
        // 缺 reason 也不是这条消息（required 字段）。
        assertNull(
            RemoteControlInbound.parse("""{"action":"LockShareState","seq":1,"state":"Failed"}"""),
        )
        // 不能把 lock_state 抢成它，也不能反过来。
        assertTrue(
            RemoteControlInbound.parse("""{"action":"LockState","seq":2,"state":"Locked"}""")
                is RemoteControlInbound.LockState,
        )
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
    fun lockState_parsesBothDirections() {
        // 真实的线上字节（native 侧 EncodeLockState 的输出形状）：没有 ok —— 它是单向推送，
        // 不是请求/应答。若哪天线上多出 ok，它会被 ack 判据抢走，这里就会红。
        val locked = RemoteControlInbound.parse("""{"action":"LockState","seq":9,"state":"Locked"}""")
        val unlocked = RemoteControlInbound.parse("""{"action":"LockState","seq":10,"state":"Unlocked"}""")
        assertTrue(locked is RemoteControlInbound.LockState)
        assertTrue(unlocked is RemoteControlInbound.LockState)
        assertTrue((locked as RemoteControlInbound.LockState).locked)
        assertEquals(9L, locked.seq)
        assertFalse((unlocked as RemoteControlInbound.LockState).locked)
        assertEquals(10L, unlocked.seq)
    }

    @Test
    fun lockState_unknownValueIsNotTreatedAsUnlocked() {
        // 这条是「不猜」的底线：不认识的取值必须当成无关帧。
        // 猜成 unlocked 的后果是——真正锁着的被控端上，界面显示「可以控制了」。
        assertNull(RemoteControlInbound.parse("""{"action":"LockState","seq":1,"state":"Sleeping"}"""))
        assertNull(RemoteControlInbound.parse("""{"action":"LockState","seq":1,"state":"locked"}"""))
        assertNull(RemoteControlInbound.parse("""{"action":"LockState","seq":1}"""))
        // 缺 seq 也拒绝：没有序号就无法丢弃迟到的旧状态。
        assertNull(RemoteControlInbound.parse("""{"action":"LockState","state":"Unlocked"}"""))
    }

    @Test
    fun unknownActionIsNotAnAck() {
        // 未来版本可能加新 action：认不出就当无关帧，绝不猜成锁屏/隐私屏。
        assertNull(RemoteControlInbound.parse("""{"action":"Reboot","seq":1,"ok":true}"""))
    }
}
