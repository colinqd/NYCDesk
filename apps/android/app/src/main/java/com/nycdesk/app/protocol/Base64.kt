package com.nycdesk.app.protocol

/**
 * 最小 Base64 编解码（纯 Kotlin，JVM 单测可直跑，不依赖 android.util.Base64）。
 *
 * 为什么不用 java.util.Base64：minSdk 24 上没有（API 26 才引入）；
 * 为什么不用 android.util.Base64：单测是 JVM 环境，调用会返回默认值导致假绿。
 * 会话层 SRP wire 的 bytes 字段（srp_client_A / salt / server_B / proof / proof_m2）
 * 全部走 base64，这里按 RFC 4648 标准实现规范编码 + 严格解码。
 */
object Base64 {
    private const val TABLE = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"
    private val DECODE = IntArray(128) { -1 }.also {
        for (i in TABLE.indices) it[TABLE[i].code] = i
    }

    fun encode(bytes: ByteArray): String {
        val out = StringBuilder((bytes.size + 2) / 3 * 4)
        var i = 0
        while (i + 3 <= bytes.size) {
            val word = (bytes[i].toInt() and 0xFF shl 16) or
                (bytes[i + 1].toInt() and 0xFF shl 8) or
                (bytes[i + 2].toInt() and 0xFF)
            out.append(TABLE[word ushr 18 and 0x3F])
            out.append(TABLE[word ushr 12 and 0x3F])
            out.append(TABLE[word ushr 6 and 0x3F])
            out.append(TABLE[word and 0x3F])
            i += 3
        }
        val remaining = bytes.size - i
        if (remaining == 1) {
            val word = (bytes[i].toInt() and 0xFF) shl 16
            out.append(TABLE[word ushr 18 and 0x3F])
            out.append(TABLE[word ushr 12 and 0x3F])
            out.append("==")
        } else if (remaining == 2) {
            val word = (bytes[i].toInt() and 0xFF shl 16) or
                (bytes[i + 1].toInt() and 0xFF shl 8)
            out.append(TABLE[word ushr 18 and 0x3F])
            out.append(TABLE[word ushr 12 and 0x3F])
            out.append(TABLE[word ushr 6 and 0x3F])
            out.append('=')
        }
        return out.toString()
    }

    /** 严格解码：非法字符 / 长度非 4 的倍数 / padding 位置错误都抛 IllegalArgumentException。 */
    fun decode(text: String): ByteArray {
        require(text.length % 4 == 0) { "base64 长度必须为 4 的倍数: ${text.length}" }
        val out = java.io.ByteArrayOutputStream((text.length / 4) * 3)
        var i = 0
        while (i < text.length) {
            val c0 = sextet(text[i])
            val c1 = sextet(text[i + 1])
            val c2raw = text[i + 2]
            val c3raw = text[i + 3]
            val pad2 = c2raw == '='
            val pad3 = c3raw == '='
            require(!pad2 || pad3) { "base64 padding 位置错误" }
            val c2 = if (pad2) 0 else sextet(c2raw)
            val c3 = if (pad3) 0 else sextet(c3raw)
            val word = c0 shl 18 or (c1 shl 12) or (c2 shl 6) or c3
            out.write(word ushr 16 and 0xFF)
            if (!pad2) out.write(word ushr 8 and 0xFF)
            if (!pad3) out.write(word and 0xFF)
            i += 4
        }
        return out.toByteArray()
    }

    private fun sextet(ch: Char): Int {
        val v = if (ch.code < DECODE.size) DECODE[ch.code] else -1
        require(v >= 0) { "非法 base64 字符 '$ch'" }
        return v
    }
}
