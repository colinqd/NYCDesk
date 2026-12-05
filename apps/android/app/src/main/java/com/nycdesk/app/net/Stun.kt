package com.nycdesk.app.net

/**
 * STUN 客户端（RFC 5389 Binding Request / Success Response）的**编解码**部分（NYCD-158）。
 *
 * 为什么 Android 侧也要有它：映射探测（"我从公网看是谁"）是打洞唯一可达目标的来源；
 * 没有 SRFLX，PunchEndpoint.observed 就是空的，对端只能拿到一个内网地址。
 * 与 native 的 `transport/stun.*` 同一份口径：20 字节头（type / length / magic / 12 字节 txid），
 * 属性 TLV；XOR-MAPPED-ADDRESS = 0x0020，OTHER-ADDRESS = 0x802C。
 *
 * 这里只做字节，不做 IO —— 收发由调用方（打洞状态机）负责，才能在单测里用固定向量钉住。
 */
object Stun {
    const val HEADER_BYTES = 20
    const val TXID_BYTES = 12
    const val TYPE_BINDING_REQUEST = 0x0001
    const val TYPE_BINDING_SUCCESS = 0x0101
    const val ATTR_XOR_MAPPED_ADDRESS = 0x0020
    const val ATTR_OTHER_ADDRESS = 0x802C
    private const val MAGIC_COOKIE: Long = 0x2112A442L

    private fun putU16BE(out: ByteArray, offset: Int, value: Int) {
        out[offset] = ((value ushr 8) and 0xFF).toByte()
        out[offset + 1] = (value and 0xFF).toByte()
    }

    private fun getU16BE(data: ByteArray, offset: Int): Int =
        ((data[offset].toInt() and 0xFF) shl 8) or (data[offset + 1].toInt() and 0xFF)

    private fun getU32BE(data: ByteArray, offset: Int): Long =
        ((data[offset].toLong() and 0xFF) shl 24) or
            ((data[offset + 1].toLong() and 0xFF) shl 16) or
            ((data[offset + 2].toLong() and 0xFF) shl 8) or
            (data[offset + 3].toLong() and 0xFF)

    /** Binding Request：20 字节、无属性。txid 必须 12 字节（回包按它匹配）。 */
    fun buildBindingRequest(txid: ByteArray): ByteArray {
        require(txid.size == TXID_BYTES) { "STUN txid 必须 $TXID_BYTES 字节" }
        val out = ByteArray(HEADER_BYTES)
        putU16BE(out, 0, TYPE_BINDING_REQUEST)
        putU16BE(out, 2, 0)
        out[4] = 0x21.toByte()
        out[5] = 0x12.toByte()
        out[6] = 0xA4.toByte()
        out[7] = 0x42.toByte()
        System.arraycopy(txid, 0, out, 8, TXID_BYTES)
        return out
    }

    /** 一个 IP:port（STUN 的映射结果或 OTHER-ADDRESS）。 */
    data class Mapped(val host: String, val port: Int)

    data class BindingResult(
        val mapped: Mapped?,
        val other: Mapped?,
        val txid: ByteArray,
    )

    private fun decodeAddress(data: ByteArray, offset: Int, length: Int): Mapped? {
        if (length < 8 || offset + length > data.size) return null
        val family = data[offset + 1].toInt() and 0xFF
        if (family != 0x01) return null // 只支持 IPv4（与 native 同一口径）
        val xorPort = getU16BE(data, offset + 2)
        val port = xorPort xor ((MAGIC_COOKIE ushr 16).toInt() and 0xFFFF)
        val address = getU32BE(data, offset + 4) xor MAGIC_COOKIE
        val host = "${(address ushr 24) and 0xFF}.${(address ushr 16) and 0xFF}." +
            "${(address ushr 8) and 0xFF}.${address and 0xFF}"
        return Mapped(host, port)
    }

    /**
     * 解一条 Binding Success Response。返回 null = 不是一条可用的回包
     * （类型/magic 不对、没有 XOR-MAPPED-ADDRESS、被截断 —— 判据与 native 的
     * `ParseBindingResponse` 一致，杂包一律当"没收到"，不许当成映射）。
     */
    fun parseBindingResponse(data: ByteArray, length: Int = data.size, expectedTxid: ByteArray? = null): BindingResult? {
        if (length < HEADER_BYTES) return null
        if (getU16BE(data, 0) != TYPE_BINDING_SUCCESS) return null
        if (getU32BE(data, 4) != MAGIC_COOKIE) return null
        val txid = data.copyOfRange(8, 8 + TXID_BYTES)
        if (expectedTxid != null) {
            if (expectedTxid.size != TXID_BYTES) return null
            for (index in 0 until TXID_BYTES) {
                if (txid[index] != expectedTxid[index]) return null
            }
        }
        var mapped: Mapped? = null
        var other: Mapped? = null
        var cursor = HEADER_BYTES
        while (cursor + 4 <= length) {
            val type = getU16BE(data, cursor)
            val attrLength = getU16BE(data, cursor + 2)
            val valueOffset = cursor + 4
            if (valueOffset + attrLength > length) break
            when (type) {
                ATTR_XOR_MAPPED_ADDRESS -> mapped = decodeAddress(data, valueOffset, attrLength)
                ATTR_OTHER_ADDRESS -> other = decodeAddress(data, valueOffset, attrLength)
            }
            // 属性按 4 字节对齐（RFC 5389 §15）。
            cursor = valueOffset + attrLength + ((4 - (attrLength % 4)) % 4)
        }
        if (mapped == null) return null
        return BindingResult(mapped, other, txid)
    }
}
