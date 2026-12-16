package com.nycdesk.app.media

import com.nycdesk.app.protocol.AnnexB

import java.io.ByteArrayOutputStream

/**
 * Annex-B 夹具（媒体编码测试共用）。
 *
 * 为什么抽出来：扫描、参数集前缀、编码器前缀补全三处的用例都要造同样的 NAL。
 * 各写一份的结果是「夹具与实现错在同一个假设上」——NYCD-18 那次就是这么来的
 * （夹具按 `x/y` 造数据，实现也读 `x/y`，33 条全绿、真机全落空）。
 * 这里的字节直接照 `native/common/include/nycdesk/media/annexb.hpp` 的判定写：
 * 4 字节起始码 + `type & 0x1F`。
 */
internal fun nal(type: Int, payload: ByteArray = byteArrayOf(0x11, 0x22)): ByteArray =
    byteArrayOf(type.toByte()) + payload

/** 把若干裸 NAL 拼成 Annex-B（每个 NAL 前一个 4 字节起始码）。 */
internal fun annexB(vararg nals: ByteArray): ByteArray {
    val out = ByteArrayOutputStream()
    for (item in nals) {
        out.write(AnnexB.START_CODE)
        out.write(item)
    }
    return out.toByteArray()
}

/** 3 字节起始码版本：用来钉「前缀统一成 4 字节」这条转换。 */
internal fun annexB3(vararg nals: ByteArray): ByteArray {
    val out = ByteArrayOutputStream()
    for (item in nals) {
        out.write(byteArrayOf(0, 0, 1))
        out.write(item)
    }
    return out.toByteArray()
}

internal val testSps: ByteArray = nal(AnnexB.NAL_SPS, byteArrayOf(0x64, 0x00, 0x1F, 0xAC.toByte()))
internal val testPps: ByteArray = nal(AnnexB.NAL_PPS, byteArrayOf(0xCE.toByte(), 0x3C, 0x80.toByte()))
internal val testIdr: ByteArray = nal(AnnexB.NAL_IDR, byteArrayOf(0x88.toByte(), 0x84.toByte(), 0x21, 0xA0.toByte()))
internal val testSlice: ByteArray = nal(AnnexB.NAL_SLICE, byteArrayOf(0x9A.toByte(), 0x02, 0x11))
