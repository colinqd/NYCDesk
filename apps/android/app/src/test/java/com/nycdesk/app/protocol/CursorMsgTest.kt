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
}
