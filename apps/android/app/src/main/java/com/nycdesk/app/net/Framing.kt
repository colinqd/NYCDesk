package com.nycdesk.app.net

/**
 * TCP 消息 framing：`[u32 小端长度][载荷]`。
 *
 * 与 native/common/include/nycdesk/transport/framing.hpp 完全对齐：
 * 长度前缀而非分隔符（载荷含任意字节/换行）；上限来自协议常量 max_message_bytes。
 * 超长帧永久 broken —— 一旦长度字段是垃圾，字节流再也无法对齐，必须断开重连。
 */
object Framing {
    const val HEADER_BYTES: Int = 4
    const val MAX_MESSAGE_BYTES: Int = 1_048_576

    /** 把载荷包成完整帧；超限抛错且不产生任何字节（不截断、不半写）。 */
    fun appendFrame(payload: ByteArray): ByteArray {
        require(payload.size <= MAX_MESSAGE_BYTES) {
            "载荷 ${payload.size} 超过上限 $MAX_MESSAGE_BYTES"
        }
        val frame = ByteArray(HEADER_BYTES + payload.size)
        frame[0] = (payload.size and 0xFF).toByte()
        frame[1] = ((payload.size ushr 8) and 0xFF).toByte()
        frame[2] = ((payload.size ushr 16) and 0xFF).toByte()
        frame[3] = ((payload.size ushr 24) and 0xFF).toByte()
        System.arraycopy(payload, 0, frame, HEADER_BYTES, payload.size)
        return frame
    }

    /** 从帧头读 u32 长度（无符号，返回 Long 以避免负数误判）。 */
    fun readLength(header: ByteArray): Long {
        require(header.size >= HEADER_BYTES) { "帧头不足 4 字节" }
        return (header[0].toLong() and 0xFF) or
            ((header[1].toLong() and 0xFF) shl 8) or
            ((header[2].toLong() and 0xFF) shl 16) or
            ((header[3].toLong() and 0xFF) shl 24)
    }
}

/**
 * 增量帧解析器：喂任意切分的字节流（半包/粘包），吐出所有已完整的帧。
 * 非线程安全，由单条连接的读取循环串行使用。
 */
class FrameReader(private val maxMessageBytes: Int = Framing.MAX_MESSAGE_BYTES) {
    private var buffer: ByteArray = ByteArray(0)
    private var brokenFlag = false

    val broken: Boolean get() = brokenFlag
    val bufferedBytes: Int get() = buffer.size

    fun feed(chunk: ByteArray): List<ByteArray> {
        if (brokenFlag) return emptyList()
        buffer = buffer + chunk
        val frames = mutableListOf<ByteArray>()
        while (true) {
            if (buffer.size < Framing.HEADER_BYTES) break
            val length = Framing.readLength(buffer)
            if (length > maxMessageBytes) {
                brokenFlag = true
                return frames
            }
            val total = Framing.HEADER_BYTES + length.toInt()
            if (buffer.size < total) break
            frames += buffer.copyOfRange(Framing.HEADER_BYTES, total)
            buffer = buffer.copyOfRange(total, buffer.size)
        }
        return frames
    }

    /** 重连时丢弃残留并解除 broken；旧连接的半帧不能带进新连接。 */
    fun reset() {
        buffer = ByteArray(0)
        brokenFlag = false
    }
}
