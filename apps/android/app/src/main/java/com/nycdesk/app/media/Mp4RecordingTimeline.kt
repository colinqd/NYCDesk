package com.nycdesk.app.media

/**
 * Local presentation timeline for MP4 recording.
 *
 * The incoming media PTS is a decode/synchronization timestamp, not necessarily elapsed wall time:
 * the sender may omit unchanged desktop frames or skip frames under load. Using it directly can
 * compress a long recording into a few milliseconds. This timeline starts at the first accepted
 * IDR and uses the recorder device's monotonic clock for every sample.
 */
internal class Mp4RecordingTimeline(
    private val minimumSampleStepUs: Long = 1_000L,
    private val defaultLastSampleDurationUs: Long = 33_333L,
) {
    private var startNs: Long? = null
    private var lastPtsUs = -1L

    val started: Boolean get() = startNs != null
    val lastPresentationTimeUs: Long get() = lastPtsUs

    /** Returns a strictly increasing MP4 PTS in microseconds, with the first sample at zero. */
    fun nextPresentationTimeUs(nowNs: Long): Long {
        val start = startNs ?: nowNs.also { startNs = it }
        val elapsedUs = ((nowNs - start).coerceAtLeast(0L)) / 1_000L
        val next = if (lastPtsUs < 0L) {
            0L
        } else {
            maxOf(elapsedUs, lastPtsUs + minimumSampleStepUs)
        }
        lastPtsUs = next
        return next
    }

    /**
     * Explicit EOS timestamp. It covers real elapsed recording time even when the last decoded
     * frame arrived well before the user pressed Stop (for example, a static remote desktop).
     */
    fun endPresentationTimeUs(stopNs: Long): Long? {
        val start = startNs ?: return null
        if (lastPtsUs < 0L) return null
        val elapsedUs = ((stopNs - start).coerceAtLeast(0L)) / 1_000L
        return maxOf(elapsedUs, lastPtsUs + defaultLastSampleDurationUs)
    }
}
