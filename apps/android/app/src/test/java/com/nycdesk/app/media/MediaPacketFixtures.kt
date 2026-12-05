package com.nycdesk.app.media

/**
 * 媒体包夹具（单元测试共用）。
 *
 * 为什么抽出来：`MediaHeader` 是**逐字节**的契约（20 字节小端，字段口径见 protocol.toml），
 * 组帧器、分流器、流号判据三处的用例都要造同样的包。各写一份的结果是「三份夹具与实现错在
 * 同一个假设上」——NYCD-18 那次（夹具按 `x/y` 造数据，实现也读 `x/y`，33 条全绿、真机全落空）
 * 就是这么来的。所以只留这一份，字段顺序直接照 [MediaHeader] 的定义摆。
 *
 * 校验不出现在这里：夹具只负责**把字段摆到线上那个位置**，是不是媒体包由被测代码自己判。
 */
internal fun mediaPacket(
    frameId: Long,
    fragIndex: Int,
    fragTotal: Int,
    payload: ByteArray,
    timestampMs: Long = 1000L,
    streamId: Int = 0,
    flags: Int = 0,
    displayId: Int = 0,
): ByteArray {
    val f = ByteArray(MediaHeader.SIZE + payload.size)
    fun u8(i: Int, v: Int) {
        f[i] = (v and 0xFF).toByte()
    }

    fun u16(i: Int, v: Int) {
        u8(i, v)
        u8(i + 1, v ushr 8)
    }

    fun u32(i: Int, v: Long) {
        u8(i, v.toInt())
        u8(i + 1, (v ushr 8).toInt())
        u8(i + 2, (v ushr 16).toInt())
        u8(i + 3, (v ushr 24).toInt())
    }

    u8(0, MediaHeader.VERSION)
    u8(1, MediaHeader.KIND_VIDEO)
    u16(2, flags)
    u32(4, frameId)
    u16(8, fragIndex)
    u16(10, fragTotal)
    u32(12, timestampMs)
    u8(16, streamId)
    u8(17, 0)
    u16(18, displayId)
    System.arraycopy(payload, 0, f, MediaHeader.SIZE, payload.size)
    return f
}
