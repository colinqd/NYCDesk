package com.nycdesk.app.protocol

/**
 * Annex-B 码流小工具（纯 Kotlin，可 JVM 单测）。
 *
 * 口径与原生侧逐条相同：扫描/统计照 `native/common/include/nycdesk/media/annexb.hpp`，
 * 参数集前缀照 `native/linux_media/encoder_openh264.cpp::CopyParameterSets`。
 * 为什么要在 Kotlin 里再写一遍而不是「相信 MediaCodec 会带上」：
 * MediaCodec 的 AVC 编码器把参数集放在 `csd-0/csd-1`（裸 NAL，不带起始码），输出流里
 * 第一个 IDR 可能带、也可能不带；**换分辨率重建编码器之后**的第一帧带不带更是看厂商实现。
 * 不带的时候对端解不出这一帧——用户看到的是黑屏，而链路上一个错误都没有。这条正是
 * `encoder.hpp:17` 的契约（「关键帧必须携带 SPS/PPS，不允许猜测 true」）。
 */
object AnnexB {
    const val NAL_SLICE = 1
    const val NAL_IDR = 5
    const val NAL_SPS = 7
    const val NAL_PPS = 8

    /** 4 字节起始码。3 字节也合法，但前缀一律用 4 字节：两种混排时肉眼判断题会变难。 */
    val START_CODE: ByteArray = byteArrayOf(0, 0, 0, 1)

    data class NalScan(
        val startCodes: Int,
        val idr: Boolean,
        val sps: Boolean,
        val pps: Boolean,
    ) {
        /** 这一帧能不能不补前缀就独立解码（IDR + 自带两套参数集）。 */
        val hasParameterSets: Boolean get() = sps && pps
    }

    /**
     * 数起始码与 NAL 类型。[offset]/[size] 用来只看一段缓冲，避免为一片数据拷贝一份数组。
     *
     * 4 字节起始码只计一次：在 i 处看到 `00 00 00` 不算，i+1 处的 `00 00 01` 才算，
     * 指针随之前进——与原生 `ScanAnnexB` 同一条判据（不然帧里多出来的那个 0 会让
     * 「起始码个数」这类对账数字凭空翻倍）。
     */
    fun scan(data: ByteArray, offset: Int = 0, size: Int = data.size - offset): NalScan {
        var startCodes = 0
        var idr = false
        var sps = false
        var pps = false
        val end = minOf(data.size, offset + size)
        var index = offset
        while (index + 3 <= end) {
            if (isStartCodeAt(data, index, end)) {
                startCodes++
                val header = index + 3
                if (header < end) {
                    when (data[header].toInt() and 0x1F) {
                        NAL_SPS -> sps = true
                        NAL_PPS -> pps = true
                        NAL_IDR -> idr = true
                    }
                }
                index += 3
            } else {
                index++
            }
        }
        return NalScan(startCodes, idr, sps, pps)
    }

    /** 遍历每个 NAL，回调 (NAL 类型, 起始码起始下标, 下一个起始码的下标——不含)。 */
    fun forEachNal(data: ByteArray, action: (type: Int, start: Int, end: Int) -> Unit) {
        var index = 0
        while (index + 3 <= data.size) {
            if (!isStartCodeAt(data, index, data.size)) {
                index++
                continue
            }
            val nalEnd = nextStartCode(data, index + 3)
            if (index + 3 < nalEnd) action(data[index + 3].toInt() and 0x1F, index, nalEnd)
            index = nalEnd
        }
    }

    /**
     * `csd-0`/`csd-1` → Annex-B 前缀。
     *
     * MediaCodec 给的 csd 是**裸 NAL**（没有起始码），而 Annex-B 要求每个 NAL 自带一个。
     * 有的实现会把起始码也塞进 csd，所以这里先判一次再补，避免拼出
     * `00 00 00 01 00 00 01 67` 这种「两个起始码夹一个空 NAL」的畸形前缀。
     */
    fun prefixFromCsd(sps: ByteArray?, pps: ByteArray?): ByteArray {
        val out = java.io.ByteArrayOutputStream()
        appendNal(out, sps)
        appendNal(out, pps)
        return out.toByteArray()
    }

    /**
     * 关键帧缺参数集时前置 [prefix]；其它情况**原样返回**（同一个数组，不拷贝）。
     *
     * 只给关键帧补：P 帧不靠参数集解码，每帧都加等于每帧多发几十字节，而且会让
     * 「帧大小」这类对账数字多出一个与画面无关的分量。
     */
    fun ensureParameterSets(frame: ByteArray, prefix: ByteArray, keyframe: Boolean): ByteArray {
        if (!keyframe || prefix.isEmpty()) return frame
        if (scan(frame).hasParameterSets) return frame
        val out = ByteArray(prefix.size + frame.size)
        prefix.copyInto(out, 0)
        frame.copyInto(out, prefix.size)
        return out
    }

    /**
     * 剥掉起始码与尾部零字节，留下 NAL 本体
     * （`csd` 给的往往没有起始码，码流里抄出来的则带起始码）。
     *
     * 尾部零字节要剥：4 字节起始码的前导 0 在扫描时会被算进**前一个** NAL，
     * 不剥的话同一个 NAL 从 csd 抄来与从码流抄来会差一个 0x00 ——「参数集没变」就会
     * 被误判成「变了」，每帧都去重建缓存。H.264 的 trailing_zero_8bits 本来就该丢，
     * RBSP 的收尾位一定是非零。
     */
    fun nalBody(nal: ByteArray): ByteArray {
        var start = when {
            nal.size >= 4 && nal[0].toInt() == 0 && nal[1].toInt() == 0 && nal[2].toInt() == 0 &&
                nal[3].toInt() == 1 -> 4
            nal.size >= 3 && nal[0].toInt() == 0 && nal[1].toInt() == 0 && nal[2].toInt() == 1 -> 3
            else -> 0
        }
        var end = nal.size
        while (end > start && nal[end - 1].toInt() == 0) end--
        if (start >= end) return ByteArray(0)
        return nal.copyOfRange(start, end)
    }

    private fun appendNal(out: java.io.ByteArrayOutputStream, nal: ByteArray?) {
        if (nal == null || nal.isEmpty()) return
        out.write(START_CODE, 0, START_CODE.size)
        val body = nalBody(nal)
        out.write(body, 0, body.size)
    }

    private fun isStartCodeAt(data: ByteArray, index: Int, end: Int): Boolean =
        index + 3 <= end && data[index].toInt() == 0 && data[index + 1].toInt() == 0 &&
            data[index + 2].toInt() == 1

    private fun nextStartCode(data: ByteArray, from: Int): Int {
        var probe = from
        while (probe + 3 <= data.size) {
            if (isStartCodeAt(data, probe, data.size)) return probe
            probe++
        }
        return data.size
    }
}

/**
 * 参数集缓存：跟着一路流走，跨编码器重建保留。
 *
 * 为什么不能只存 `csd-0/csd-1`：部分实现的 csd 是空的（surface 输入时参数集只在码流里），
 * 也有实现在重建之后不再重发 csd。两条来源都记，谁先到用谁；[observeAnnexB] 在码流里
 * 看到新的参数集就覆盖——换分辨率之后 SPS 必然变，留着旧的等于给对端一份对不上的参数集，
 * 那比不带更糟（解码器按错参数集初始化，画面尺寸与切分全错）。
 */
class ParameterSetCache {
    /** 一套参数集的**本体**（裸 NAL，不带起始码）—— 即 MediaCodec 的 `csd-0`/`csd-1`。 */
    data class Sets(val sps: ByteArray, val pps: ByteArray)

    private var sps: ByteArray? = null
    private var pps: ByteArray? = null

    /** 两半都在才算有：只有 SPS 的前缀解不出画面（见 [prefix]）。 */
    val hasParameterSets: Boolean get() = synchronized(this) { sps != null && pps != null }

    /**
     * 可直接前置到关键帧前的字节；**缺一半时返回空**。
     * 只带 SPS 的前缀解不出任何画面，发出去只是每帧多几十字节。
     */
    @Synchronized
    fun prefix(): ByteArray =
        if (!hasParameterSets) ByteArray(0) else AnnexB.prefixFromCsd(sps, pps)

    /**
     * 当前这一套参数集本体；缺一半时为 null。
     *
     * 为什么单独要一份「不带起始码」的：`csd-0`/`csd-1` 要的是裸 NAL，而 [prefix] 是给
     * Annex-B 码流用的（每个 NAL 自带起始码）。两种形态混用，要么解码器拒收，要么
     * 拼出「两个起始码夹一个空 NAL」的畸形前缀（见 `AnnexBTest` 里那条用例）。
     */
    @Synchronized
    fun snapshot(): Sets? {
        val spsBody = sps ?: return null
        val ppsBody = pps ?: return null
        return Sets(AnnexB.nalBody(spsBody), AnnexB.nalBody(ppsBody))
    }

    /**
     * 忘掉手里的参数集（换会话时用）。
     *
     * 为什么必须能清：被控端换了（或同一台换分辨率），上一场那套 SPS 与新码流对不上。
     * 拿旧参数集 configure 出来的解码器会按错的尺寸/切分解，比「没有参数集」更糟 ——
     * 后者至少还能靠码流带内重发恢复。会话边界（[com.nycdesk.app.media.VideoReceivePath.release]）
     * 一律清掉，新会话从自己的第一颗 IDR 重新学。
     */
    @Synchronized
    fun reset() {
        sps = null
        pps = null
    }

    /** 记录 MediaCodec 的 csd（裸 NAL）。返回是否真的变了。 */
    @Synchronized
    fun observeCsd(csd0: ByteArray?, csd1: ByteArray?): Boolean {
        var changed = false
        if (csd0 != null && csd0.isNotEmpty() && !normalize(csd0).contentEquals(sps)) {
            sps = normalize(csd0)
            changed = true
        }
        if (csd1 != null && csd1.isNotEmpty() && !normalize(csd1).contentEquals(pps)) {
            pps = normalize(csd1)
            changed = true
        }
        return changed
    }

    /** 从一段码流里抄参数集。返回是否真的变了。 */
    @Synchronized
    fun observeAnnexB(frame: ByteArray): Boolean {
        var changed = false
        AnnexB.forEachNal(frame) { type, start, end ->
            when (type) {
                AnnexB.NAL_SPS -> {
                    val nal = normalizedSlice(frame, start, end)
                    if (!nal.contentEquals(sps)) {
                        sps = nal
                        changed = true
                    }
                }
                AnnexB.NAL_PPS -> {
                    val nal = normalizedSlice(frame, start, end)
                    if (!nal.contentEquals(pps)) {
                        pps = nal
                        changed = true
                    }
                }
            }
        }
        return changed
    }

    private fun normalizedSlice(data: ByteArray, start: Int, end: Int): ByteArray =
        AnnexB.START_CODE + AnnexB.nalBody(data.copyOfRange(start, end))

    private fun normalize(nal: ByteArray): ByteArray = AnnexB.START_CODE + AnnexB.nalBody(nal)
}
