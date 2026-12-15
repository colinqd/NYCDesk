package com.nycdesk.app.protocol

import java.io.ByteArrayOutputStream

/** H.264 Annex-B access unit → MP4/AVC length-prefixed sample. Pure Kotlin for JVM tests. */
object H264Mp4Sample {
    data class Sample(val bytes: ByteArray, val hasVideo: Boolean, val hasIdr: Boolean)

    fun fromAnnexB(annexB: ByteArray): Sample {
        val out = ByteArrayOutputStream(annexB.size)
        var hasVideo = false
        var hasIdr = false
        AnnexB.forEachNal(annexB) { type, start, end ->
            // SPS/PPS are carried out-of-band in MediaFormat csd-0/csd-1.
            if (type == AnnexB.NAL_SPS || type == AnnexB.NAL_PPS) return@forEachNal
            val body = AnnexB.nalBody(annexB.copyOfRange(start, end))
            if (body.isEmpty()) return@forEachNal
            if (type in 1..5) hasVideo = true
            if (type == AnnexB.NAL_IDR) hasIdr = true
            val size = body.size
            out.write(byteArrayOf(
                (size ushr 24).toByte(),
                (size ushr 16).toByte(),
                (size ushr 8).toByte(),
                size.toByte(),
            ))
            out.write(body)
        }
        return Sample(out.toByteArray(), hasVideo, hasIdr)
    }

    /**
     * MediaMuxer AVC csd-0/csd-1 buffers use Annex-B NAL framing.
     * ParameterSetCache.Sets stores bare NAL bodies, so add exactly one four-byte start code.
     */
    fun codecSpecificData(nal: ByteArray): ByteArray {
        val body = AnnexB.nalBody(nal)
        require(body.isNotEmpty()) { "H.264 codec-specific NAL is empty" }
        return AnnexB.START_CODE + body
    }
}
