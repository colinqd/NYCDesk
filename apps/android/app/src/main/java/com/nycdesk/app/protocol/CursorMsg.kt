package com.nycdesk.app.protocol

/**
 * 光标通道的三条消息（schema_rev 26，NYCD-201）：`session.cursor`(42) /
 * `session.cursor_shape`(43) / `session.cursor_shape_request`(44)。
 *
 * 为什么单独一个文件而不是塞进 [Msg]：这三条是**新的一个方向**（被控端 → 主控端的连续状态），
 * 与 [Msg] 里那些"主控端发出去的输入/控制"不是同一类事实。把它们放在一起，下一次改协议的人
 * 会以为光标也是主控端主动发的。
 *
 * 字段名与类型逐字对齐 protocol/schema/protocol.toml；这里不发明任何字段（生成物在
 * Dart/Go/C++ 三侧，Kotlin 一直是手写绑定，判据由 contract 门禁与 native 单测两侧钉住）。
 */
object CursorMsg {
    /** `session.cursor_shape_request` 的 wire 文本（裸 JSON，无信封）。 */
    fun shapeRequest(shapeId: Long): String =
        Json.stringify(Json.obj("shape_id" to shapeId))

    /** `session.cursor` 的一次解码结果。 */
    data class Cursor(
        val seq: Long,
        val visible: Boolean,
        val xNorm: Int,
        val yNorm: Int,
        val shapeId: Long,
        val ptsUs: Long,
        val transformVersion: Long,
        val displayId: Int,
    )

    /** `session.cursor_shape` 的一次解码结果；`pixels` 是 BGRA 行优先。 */
    data class Shape(
        val shapeId: Long,
        val width: Int,
        val height: Int,
        val hotspotX: Int,
        val hotspotY: Int,
        val pixels: ByteArray,
    ) {
        /** 位图长度必须恰好是 width*height*4：不符就按坏包丢弃，不许按声明的宽高去读越界。 */
        fun isValid(): Boolean =
            width > 0 && height > 0 && pixels.size.toLong() == width.toLong() * height * 4L &&
                shapeId != 0L

        /**
         * BGRA（行优先，width*height*4）→ ARGB 像素，长度不符时给 `null`。
         *
         * 为什么在共享层而不是绘制层：这是**字节布局**的换算（协议那一侧定下来的格式），
         * 不是 Canvas 调用。放在这里才能用 JVM 单测钉住通道序（BGR 与 RGB 反了的表现是
         * 指针颜色不对，肉眼在小尺寸位图上几乎看不出来）。
         */
        fun argbPixels(): IntArray? {
            if (!isValid()) return null
            val out = IntArray(width * height)
            for (index in out.indices) {
                val base = index * 4
                val b = pixels[base].toInt() and 0xFF
                val g = pixels[base + 1].toInt() and 0xFF
                val r = pixels[base + 2].toInt() and 0xFF
                val a = pixels[base + 3].toInt() and 0xFF
                out[index] = (a shl 24) or (r shl 16) or (g shl 8) or b
            }
            return out
        }
    }

    /**
     * 判据与 native 侧 `protocol_dispatch.hpp` 的 `IsCursorJson` 逐条对应：
     * 有 `pts_us` + `seq`，且没有 `pixels`。**不能只看 shape_id** —— cursor 与
     * shape_request 共用它，判错的表现是指针跳到屏幕左上角。
     */
    fun isCursor(body: Map<*, *>): Boolean =
        body["pts_us"] != null && body["seq"] != null && body["pixels"] == null

    /** `IsCursorShapeJson`：有 `pixels` + `shape_id`。 */
    fun isShape(body: Map<*, *>): Boolean =
        body["pixels"] != null && body["shape_id"] != null

    /**
     * 判据与 native 侧 `IsCursorFallbackJson` 逐条对应：`baked` + `reason` + `timestamp_us`
     * 三把键同时在场，且没有 bye 的 `code`。**不能只看 reason** —— bye 与
     * keyframe_request 都带它。
     */
    fun isFallback(body: Map<*, *>): Boolean =
        body["code"] == null && body["baked"] != null && body["reason"] != null &&
            body["timestamp_us"] != null

    /** 解码 `session.cursor_fallback`：`(baked, reason, lastSeq)`；缺 reason = 坏包。 */
    fun parseFallback(body: Map<*, *>): Triple<Boolean, String, Long>? {
        val reason = body["reason"] as? String ?: return null
        return Triple(body["baked"] == true, reason, (body["last_seq"] as? Number)?.toLong() ?: 0L)
    }

    /** `IsCursorShapeRequestJson`：键集合只有 `shape_id`（被控端收到时用它判"要形状"）。 */
    fun isShapeRequest(body: Map<*, *>): Boolean =
        body.size == 1 && body["shape_id"] != null

    fun parseCursor(body: Map<*, *>): Cursor? {
        val seq = (body["seq"] as? Number)?.toLong() ?: return null
        val x = (body["x_norm"] as? Number)?.toInt() ?: return null
        val y = (body["y_norm"] as? Number)?.toInt() ?: return null
        return Cursor(
            seq = seq,
            visible = body["visible"] == true,
            // 越界值夹回 0..10000：被控端按契约只发这个范围，客户端夹一下是防御，
            // 不夹的话一次坏包就会把指针画到画面外面。
            xNorm = x.coerceIn(0, 10000),
            yNorm = y.coerceIn(0, 10000),
            shapeId = (body["shape_id"] as? Number)?.toLong() ?: 0L,
            ptsUs = (body["pts_us"] as? Number)?.toLong() ?: 0L,
            transformVersion = (body["transform_version"] as? Number)?.toLong() ?: 0L,
            displayId = (body["display_id"] as? Number)?.toInt() ?: 0,
        )
    }

    fun parseShape(body: Map<*, *>): Shape? {
        val shapeId = (body["shape_id"] as? Number)?.toLong() ?: return null
        val width = (body["width"] as? Number)?.toInt() ?: return null
        val height = (body["height"] as? Number)?.toInt() ?: return null
        val encoded = body["pixels"] as? String ?: return null
        val pixels = try {
            Base64.decode(encoded)
        } catch (_: RuntimeException) {
            return null
        }
        return Shape(
            shapeId = shapeId,
            width = width,
            height = height,
            hotspotX = (body["hotspot_x"] as? Number)?.toInt() ?: 0,
            hotspotY = (body["hotspot_y"] as? Number)?.toInt() ?: 0,
            pixels = pixels,
        )
    }
}
