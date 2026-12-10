package com.nycdesk.app.protocol

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 光标通道的线上口径（schema_rev 26，NYCD-201）。
 *
 * 守的是「两端的判据必须逐条对应」：native 侧 `protocol_dispatch.hpp` 的
 * IsCursorJson / IsCursorShapeJson / IsCursorShapeRequestJson 与这里的 isCursor / isShape /
 * isShapeRequest 是同一份事实的两份实现。判错的后果很具体 —— cursor 与 shape_request 共用
 * `shape_id`，一条请求被读成「位置 (0,0) 的 cursor」时，指针会跳到屏幕左上角。
 */
class CursorMsgTest {

    private fun shapeWire(shapeId: Long = 5L): Map<*, *> = mapOf(
        "shape_id" to shapeId,
        "width" to 2,
        "height" to 2,
        "hotspot_x" to 0,
        "hotspot_y" to 1,
        "pixels" to Base64.encode(ByteArray(16) { 0x20 }),
    )

    private fun cursorWire(
        seq: Long = 3L,
        x: Int = 2500,
        y: Int = 7500,
        pts: Long = 66_000L,
    ): Map<*, *> = mapOf(
        "seq" to seq,
        "visible" to true,
        "x_norm" to x,
        "y_norm" to y,
        "shape_id" to 5L,
        "pts_us" to pts,
        "transform_version" to 2L,
        "display_id" to 0L,
    )

    @Test
    fun `shape_request 是裸 JSON，只有 shape_id 一个键`() {
        val root = Json.parse(CursorMsg.shapeRequest(9L)) as Map<*, *>
        assertNull(root["id"])
        assertEquals(1, root.size)
        assertEquals(9L, (root["shape_id"] as Number).toLong())
        assertTrue(CursorMsg.isShapeRequest(root))
        // 协商信号：shape_id = 0 也必须能编出来（"我支持光标通道"）。
        val announce = Json.parse(CursorMsg.shapeRequest(0L)) as Map<*, *>
        assertEquals(0L, (announce["shape_id"] as Number).toLong())
    }

    @Test
    fun `三条消息的判据互斥且与 native 一致`() {
        val cursor = Json.parse(Json.stringify(cursorWire())) as Map<*, *>
        val shape = Json.parse(Json.stringify(shapeWire())) as Map<*, *>
        val request = Json.parse(CursorMsg.shapeRequest(5L)) as Map<*, *>

        assertTrue(CursorMsg.isCursor(cursor))
        assertFalse(CursorMsg.isShape(cursor))
        assertFalse(CursorMsg.isShapeRequest(cursor))

        assertTrue(CursorMsg.isShape(shape))
        assertFalse(CursorMsg.isCursor(shape))
        assertFalse(CursorMsg.isShapeRequest(shape))

        assertTrue(CursorMsg.isShapeRequest(request))
        assertFalse(CursorMsg.isCursor(request))
        assertFalse(CursorMsg.isShape(request))
    }

    @Test
    fun `cursor 解析逐字段并有缺省`() {
        val parsed = CursorMsg.parseCursor(Json.parse(Json.stringify(cursorWire())) as Map<*, *>)
        assertNotNull(parsed)
        parsed!!
        assertEquals(3L, parsed.seq)
        assertTrue(parsed.visible)
        assertEquals(2500, parsed.xNorm)
        assertEquals(7500, parsed.yNorm)
        assertEquals(5L, parsed.shapeId)
        assertEquals(66_000L, parsed.ptsUs)
        assertEquals(2L, parsed.transformVersion)

        // 越界值夹回 0..10000：一次坏包不该把指针画到画面外面。
        val wild = Json.parse(Json.stringify(cursorWire(x = 70000))) as Map<*, *>
        assertEquals(10000, CursorMsg.parseCursor(wild)!!.xNorm)
        // 缺必填 seq：解析失败（宁可丢一条，也不要拿一个序号未知的状态去覆盖）。
        val noSeq = Json.parse(Json.stringify(cursorWire().minus("seq"))) as Map<*, *>
        assertNull(CursorMsg.parseCursor(noSeq))
    }

    @Test
    fun `shape 解析做位图长度校验`() {
        val parsed = CursorMsg.parseShape(Json.parse(Json.stringify(shapeWire())) as Map<*, *>)
        assertNotNull(parsed)
        assertTrue(parsed!!.isValid())
        assertEquals(1, parsed.hotspotY)

        // 长度不是 width*height*4：isValid 必须为假（客户端据此丢弃，绝不按声明尺寸读越界）。
        val truncated = CursorMsg.Shape(5L, 2, 2, 0, 0, ByteArray(12))
        assertFalse(truncated.isValid())
        // shape_id = 0 是「没有形状」的保留值。
        assertFalse(CursorMsg.Shape(0L, 2, 2, 0, 0, ByteArray(16)).isValid())
        // 非法 base64：解析失败而不是抛到调用方。
        val bad = mapOf("shape_id" to 1L, "width" to 1, "height" to 1, "pixels" to "!!!")
        assertNull(CursorMsg.parseShape(bad))
    }

    @Test
    fun `BGRA 转 ARGB 的通道序`() {
        // 一个像素、四个字节：B G R A = 1 2 3 4 → ARGB = 0x04030201。
        // 通道序反了的表现是「指针颜色不对」，小尺寸位图上肉眼几乎看不出来，所以钉在这里。
        val one = CursorMsg.Shape(5L, 1, 1, 0, 0, byteArrayOf(1, 2, 3, 4))
        val argb = one.argbPixels()
        assertNotNull(argb)
        assertEquals(0x04030201, argb!![0])
        // 长度不符：不给半条像素去画（调用方拿到 null 就这一帧不画）。
        assertNull(CursorMsg.Shape(5L, 2, 2, 0, 0, ByteArray(12)).argbPixels())
    }

    private fun fallbackWire(
        baked: Boolean = true,
        reason: String = "IdleTimeout",
        lastSeq: Long = 9L,
        timestampUs: Long = 1234567L,
    ): Map<*, *> = mapOf(
        "baked" to baked,
        "reason" to reason,
        "last_seq" to lastSeq,
        "timestamp_us" to timestampUs,
    )

    @Test
    fun `fallback 与 bye、cursor、请求互不吃错`() {
        val fallback = fallbackWire()
        assertTrue(CursorMsg.isFallback(fallback))
        assertFalse(CursorMsg.isCursor(fallback))
        assertFalse(CursorMsg.isShape(fallback))
        assertFalse(CursorMsg.isShapeRequest(fallback))

        // bye 也带 reason（而且键集合小），绝不能读成回退。
        val bye = mapOf("code" to "NORMAL", "reason" to "user")
        assertFalse(CursorMsg.isFallback(bye))
        // keyframe_request 也带 reason。
        assertFalse(CursorMsg.isFallback(mapOf("reason" to "Nack", "frame_id" to 3L)))
        // cursor 带 seq/pts_us，没有 baked/reason。
        assertFalse(CursorMsg.isFallback(cursorWire()))
        // 缺 timestamp_us 的半条：不认（宁可当未知消息，也不要拿半条状态去切开关）。
        assertFalse(CursorMsg.isFallback(fallbackWire().minus("timestamp_us")))
    }

    @Test
    fun `fallback 解码 baked 与 reason`() {
        val parsed = CursorMsg.parseFallback(
            Json.parse(Json.stringify(fallbackWire(baked = false, reason = "SendFailed"))) as Map<*, *>,
        )
        assertNotNull(parsed)
        // 只解主控端真正要用的两件事：画不画本地光标（baked）与水位（last_seq）。
        // timestamp_us 在 Android 侧不参与判据（对齐用的是视频帧 pts），刻意不解析。
        assertEquals(false, parsed!!.first)
        assertEquals("SendFailed", parsed.second)
        assertEquals(9L, parsed.third)
        // reason 缺失 = 坏包（reason 是 required）。
        assertNull(CursorMsg.parseFallback(mapOf("baked" to true, "timestamp_us" to 1L)))
    }
}
