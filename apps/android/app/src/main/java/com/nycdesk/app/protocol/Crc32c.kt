package com.nycdesk.app.protocol

/**
 * CRC32C（Castagnoli，反转多项式 0x82F63B78）：file_chunk 的逐块校验。
 *
 * 为什么不直接用 `java.util.zip.CRC32C`：它在 Android 上的可用 API 级别不确定（JVM 单测
 * 能跑、真机可能 NoClassDefFoundError），而这条校验恰好在**真机**上才有意义；真机崩一次
 * 就是整次传输失败。查表实现只有二十来行，且与 native `common/crc32c.cpp` 逐位同构 ——
 * 两端算出的值必须相同，否则每一块都会被对端判成坏块。
 *
 * 为什么是 CRC32C 而不是整文件 SHA-256：SHA-256 只在 file_done 时才有结论，坏块要等到
 * 最后一刻才知道；逐块 CRC 的唯一目的是**早失败**。
 */
object Crc32c {
    private val TABLE: IntArray = IntArray(256) { index ->
        var value = index
        for (bit in 0 until 8) {
            value = if (value and 1 != 0) (value ushr 1) xor 0x82F63B78.toInt() else value ushr 1
        }
        value
    }

    /** 终值（已做最终异或），可直接与 wire 上的 `crc32c` 字段比较；空输入为 0。 */
    fun of(data: ByteArray, length: Int = data.size): Int {
        var state = 0xFFFFFFFF.toInt()
        for (index in 0 until length) {
            state = (state ushr 8) xor TABLE[(state xor data[index].toInt()) and 0xFF]
        }
        return state xor 0xFFFFFFFF.toInt()
    }
}
