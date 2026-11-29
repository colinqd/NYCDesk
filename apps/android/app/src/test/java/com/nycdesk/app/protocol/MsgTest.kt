package com.nycdesk.app.protocol

import com.nycdesk.app.input.NormalizedPoint
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class MsgTest {

    @Test
    fun envelope_matchesServerShape() {
        val wire = Msg.ping(9L, 1234L)
        assertEquals("""{"id":106,"body":{"nonce":9,"sent_at_ms":1234}}""", wire)
    }

    @Test
    fun lookup_carriesSixDigitCode() {
        val wire = Msg.lookup("123456")
        assertEquals("""{"id":102,"body":{"code":"123456","requester_addr":""}}""", wire)
    }

    @Test
    fun input_isRawJsonNoEnvelope() {
        // 关键：会话层是裸 JSON（顶层直接是 kind/seq），不能包 {id,body}。
        // 第一轮真机曾错用 envelope，被控端 HandleJson 看不到 kind，input 被丢弃。
        val wire = Msg.mouseMove(3L, NormalizedPoint(5000, 10000))
        val root = Json.parse(wire) as Map<*, *>
        assertEquals(null, root["id"])      // 顶层无 id
        assertEquals(null, root["body"])    // 顶层无 body
        assertEquals("MouseMove", root.str("kind"))
        assertEquals(3L, root.long("seq"))
        assertEquals(5000L, root.long("x_norm"))
        assertEquals(10000L, root.long("y_norm"))
        assertEquals(0L, root.long("x"))
        assertEquals(0L, root.long("y"))
        // 全字段必须与 native EncodeInput 一致（缺字段会被 DecodeInput 拒收）
        for (key in listOf(
            "kind", "seq", "x_norm", "y_norm", "x", "y", "dx", "dy",
            "button", "down", "wheel", "scan_code", "modifiers", "display_id",
        )) assertTrue("缺字段 $key", root.containsKey(key))
    }

    @Test
    fun input_releaseAll_stillCarriesRequiredNormFields() {
        val root = Json.parse(Msg.releaseAll(4L)) as Map<*, *>
        assertEquals("ReleaseAll", root.str("kind"))
        assertEquals("None", root.str("button"))
        assertEquals(0L, root.long("x_norm"))
        assertEquals(0L, root.long("y_norm"))
    }

    @Test
    fun input_types_buttonWheelRelative() {
        val p = NormalizedPoint(2500, 7500)
        val btn = Json.parse(Msg.mouseButton(5L, p, Msg.BUTTON_RIGHT, true)) as Map<*, *>
        assertEquals("MouseButton", btn.str("kind"))
        assertEquals("Right", btn.str("button"))
        assertEquals(true, btn["down"])
        assertEquals(2500L, btn.long("x_norm"))

        val wheel = Json.parse(Msg.mouseWheel(6L, -120, p)) as Map<*, *>
        assertEquals("MouseWheel", wheel.str("kind"))
        assertEquals(-120L, wheel.long("wheel"))

        val rel = Json.parse(Msg.mouseRelative(7L, 15, -8)) as Map<*, *>
        assertEquals("MouseMove", rel.str("kind"))
        assertEquals(15L, rel.long("dx"))
        assertEquals(-8L, rel.long("dy"))
        assertEquals(0L, rel.long("x_norm"))
    }

    @Test
    fun input_compatAliasStillWorks() {
        val move = Json.parse(Msg.input(8L, NormalizedPoint(10, 20))) as Map<*, *>
        assertEquals("MouseMove", move.str("kind"))
        val release = Json.parse(Msg.input(9L, null)) as Map<*, *>
        assertEquals("ReleaseAll", release.str("kind"))
    }

    @Test
    fun replyParse_pingLookupAndError() {
        val ping = Reply.parse("""{"id":112,"body":{"nonce":9,"sent_at_ms":1,"server_at_ms":2}}""")
        assertTrue(ping is Reply.Ping && ping.nonce == 9L)

        val lookup = Reply.parse(
            """{"id":109,"body":{"device":{"device_id":"dev-1"},"candidates":""" +
                """[{"addr":"192.168.110.228","port":47777,"proto":"tcp","kind":"host","priority":1}],"expires_at_ms":99}}""",
        )
        assertTrue(lookup is Reply.Lookup)
        assertEquals("dev-1", (lookup as Reply.Lookup).deviceId)
        assertEquals("192.168.110.228", lookup.candidates[0].addr)
        assertEquals(47777, lookup.candidates[0].port)

        val err = Reply.parse("""{"id":107,"body":{"code":"PAIR_CODE_INVALID","message":"无效","retry_after_ms":0}}""")
        assertTrue(err is Reply.Error && err.code == "PAIR_CODE_INVALID")
    }

    @Test
    fun relayRequest_carriesOnlySessionId() {
        // 申请中继只发 session_id：addr/port/token/expires_at_ms 由服务器签发后填满
        // （schema 里它们不 required 正是为了这条入站路径能走同一条 validate）。
        val root = Json.parse(Msg.relayRequest("sess-42")) as Map<*, *>
        assertEquals(105L, root.long("id"))
        val body = root.obj("body")!!
        assertEquals("sess-42", body.str("session_id"))
        assertEquals(null, body.str("addr"))
        assertEquals(null, body.str("token"))
        assertEquals(null, body.long("expires_at_ms"))
    }

    @Test
    fun relayGrant_parsesPushedAuthorization() {
        // 105 的推送形态（服务器填满四个字段）。字段名逐字取自 schema：addr/port/token/expires_at_ms。
        val grant = Reply.parse(
            """{"id":105,"body":{"session_id":"sess-42","addr":"100.27.204.28","port":8443,""" +
                """"token":"nrt1.payload.sig","expires_at_ms":1700000000000}}""",
        )
        assertTrue(grant is Reply.Relay)
        grant as Reply.Relay
        assertEquals("sess-42", grant.sessionId)
        assertEquals("100.27.204.28", grant.addr)
        assertEquals(8443, grant.port)
        assertEquals("nrt1.payload.sig", grant.token)
        assertEquals(1700000000000L, grant.expiresAtMs)
    }

    @Test
    fun register_carriesPubKeyAsBase64() {
        // pub_key 在 wire 上是 base64（Go []byte 的编码口径）。用一段已知的 4 字节做往返，
        // 断言"发出去的字符串解回来就是原字节"——否则服务端 TOFU 比的是另一串东西。
        val spki = byteArrayOf(0x30, 0x59, 0x01, 0x7F)
        val root = Json.parse(Msg.register("nycdesk-viewer-abc", spki)) as Map<*, *>
        assertEquals(101L, root.long("id"))
        val body = root.obj("body")!!
        assertEquals("nycdesk-viewer-abc", body.str("device_id"))
        val encoded = body.str("pub_key")!!
        assertArrayEquals(spki, Base64.decode(encoded))
    }

    @Test
    fun register_omitsPubKeyWhenAbsent() {
        // 身份不可用时不能发占位串：字段整个缺席，让服务端按"没有公钥"处理。
        val body = Msg.registerBody("nycdesk-viewer-abc", null)
        assertEquals(setOf("device_id"), body.keys)
    }

    @Test
    fun connect_carriesSessionDeviceAndPubKey() {
        val spki = byteArrayOf(0x04, 0x11, 0x22)
        val root = Json.parse(Msg.connect("sess-1", "dev-host", spki)) as Map<*, *>
        assertEquals(103L, root.long("id"))
        val body = root.obj("body")!!
        assertEquals("sess-1", body.str("session_id"))
        assertEquals("dev-host", body.str("device_id"))
        assertArrayEquals(spki, Base64.decode(body.str("pub_key")!!))

        // 不带身份时 key 必须缺席（服务端据此走"不做 TOFU 绑定"）。
        val bare = Json.parse(Msg.connect("sess-2", "dev-host", null)) as Map<*, *>
        assertEquals(setOf("session_id", "device_id"), bare.obj("body")!!.keys)
    }

    @Test
    fun replyParse_lookupCarriesDisplayTable() {
        // 屏表挂在 device 里（signaling.register 上报、lookup_reply 原样回传）。
        // 缺省（旧 host）必须是空表 —— 界面据此隐藏选择入口。
        val lookup = Reply.parse(
            """{"id":109,"body":{"device":{"device_id":"dev-2","displays":[""" +
                """{"id":1,"x":0,"y":0,"width":1920,"height":1080,"scale":1.0},""" +
                """{"id":2,"x":1920,"y":0,"width":2560,"height":1440,"scale":1.25}]},""" +
                """"candidates":[{"addr":"10.0.0.2","port":47777,"proto":"tcp","kind":"host","priority":1}],""" +
                """"expires_at_ms":99}}""",
        )
        assertTrue(lookup is Reply.Lookup)
        val displays = (lookup as Reply.Lookup).displays
        assertEquals(2, displays.size)
        assertEquals(1, displays[0].id)
        assertTrue(displays[0].isPrimary)
        assertEquals(1920, displays[1].x)
        assertEquals(2560, displays[1].width)
        assertEquals(1.25, displays[1].scale, 1e-6)
        assertTrue(!displays[1].isPrimary)
        assertEquals("主屏 1920×1080", displays[0].compactLabel())
        assertEquals("屏2 2560×1440 · 125%", displays[1].compactLabel())

        val legacy = Reply.parse(
            """{"id":109,"body":{"device":{"device_id":"old"},"candidates":[],"expires_at_ms":1}}""",
        )
        assertEquals(0, (legacy as Reply.Lookup).displays.size)
    }

    @Test
    fun start_carriesDisplayIdAsRawSessionMessage() {
        // 切屏走 session.start（协议里 display_id 的既定承载），与 session.input 一样是裸 JSON：
        // 包了信封就被控端只看到 id/body、看不到 session_id/role，START 会被丢弃。
        val wire = Msg.start("android-1", 2)
        val root = Json.parse(wire) as Map<*, *>
        assertEquals(null, root["id"])
        assertEquals("android-1", root.str("session_id"))
        assertEquals("Client", root.str("role"))
        assertEquals("Office", root.str("profile"))
        assertEquals(2L, root.long("display_id"))
    }

    @Test
    fun input_carriesSelectedDisplayId() {
        val move = Json.parse(Msg.mouseMove(1L, NormalizedPoint(100, 200), displayId = 2)) as Map<*, *>
        assertEquals(2L, move.long("display_id"))
        val button = Json.parse(
            Msg.mouseButton(2L, NormalizedPoint(100, 200), Msg.BUTTON_LEFT, true, displayId = 2),
        ) as Map<*, *>
        assertEquals(2L, button.long("display_id"))
        // 不传时恒 0（单屏/旧 host 路径逐字节不变）。
        val plain = Json.parse(Msg.mouseMove(3L, NormalizedPoint(1, 2))) as Map<*, *>
        assertEquals(0L, plain.long("display_id"))
    }

    @Test
    fun replyParse_registerAndConnect() {
        val register = Reply.parse("""{"id":108,"body":{"device_id":"v-1","pair_code":"123456","expires_at_ms":9}}""")
        assertTrue(register is Reply.Register)
        assertEquals("v-1", (register as Reply.Register).deviceId)
        assertEquals("123456", register.pairCode)

        val connect = Reply.parse("""{"id":110,"body":{"session_id":"s-9","device_id":"h-1"}}""")
        assertTrue(connect is Reply.Connect)
        assertEquals("s-9", (connect as Reply.Connect).sessionId)
        assertEquals("h-1", connect.deviceId)
    }

    @Test
    fun clickFrames_alwaysDeclareLandingPointBeforeTheButton() {
        // 2026-11-28 真机报的「点了没落在我点的地方」的回归锁：宿主只认上一条 MouseMove
        // 的坐标（input_pipeline.cpp:113-126），所以每一帧按键前面都必须有一条同点的定位帧，
        // 哪怕这个点和上一条完全一样（曾经被「落点未变就省略」的抑制吞掉）。
        val point = NormalizedPoint(8333, 1708)
        val frames = Msg.clickFrames(10L, point, Msg.BUTTON_LEFT, down = true)
        assertEquals(2, frames.size)

        val move = Json.parse(frames[0]) as Map<*, *>
        val button = Json.parse(frames[1]) as Map<*, *>
        assertEquals(Msg.KIND_MOUSE_MOVE, move.str("kind"))
        assertEquals(Msg.KIND_MOUSE_BUTTON, button.str("kind"))
        // seq 连续：两条帧都属于这一次点击，乱序会让宿主的 pending move 落到别的事件上。
        assertEquals(10L, move.long("seq"))
        assertEquals(11L, button.long("seq"))
        // 落点必须一致：定位帧与按键帧说的必须是同一个点。
        assertEquals(8333L, move.long("x_norm"))
        assertEquals(1708L, move.long("y_norm"))
        assertEquals(8333L, button.long("x_norm"))
        assertEquals(1708L, button.long("y_norm"))
        // 定位帧是绝对语义：dx/dy 必须是 0，否则宿主会当成相对位移，落点等于没声明。
        assertEquals(0L, move.long("dx"))
        assertEquals(0L, move.long("dy"))
    }

    @Test
    fun clickFrames_repeatAtSamePointStillEmitsBothFrames() {
        // 同一个点连点两次：两次都必须各带一条定位帧。这条用例就是「未变就省略」的墓碑。
        val point = NormalizedPoint(5000, 5000)
        val first = Msg.clickFrames(20L, point, Msg.BUTTON_LEFT, down = true)
        val second = Msg.clickFrames(22L, point, Msg.BUTTON_LEFT, down = true)
        assertEquals(2, first.size)
        assertEquals(2, second.size)
        assertEquals(Msg.KIND_MOUSE_MOVE, (Json.parse(second[0]) as Map<*, *>).str("kind"))
        assertEquals(5000L, (Json.parse(second[0]) as Map<*, *>).long("x_norm"))
    }
}
