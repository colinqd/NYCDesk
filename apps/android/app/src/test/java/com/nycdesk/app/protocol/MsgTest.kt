package com.nycdesk.app.protocol

import com.nycdesk.app.input.NormalizedPoint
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
}
