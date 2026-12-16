package com.nycdesk.app.protocol

/**
 * Monotonic MP4 time base. Wire PTS tracks source/decode cadence and can compress elapsed time
 * when static frames are skipped, so recording timestamps are based on the local monotonic clock.
 */
internal class Mp4RecordingTimeline {
    private var startNs = -1L
    private var lastPtsUs = -1L

    fun nextPresentationTimeUs(nowNs: Long): Long {
        if (startNs < 0L) startNs = nowNs
        val elapsedUs = (nowNs - startNs).coerceAtLeast(0L) / 1_000L
        return maxOf(elapsedUs, (lastPtsUs + 1_000L).takeIf { lastPtsUs >= 0L } ?: 0L)
            .also { lastPtsUs = it }
    }

    fun endPresentationTimeUs(stopNs: Long): Long? {
        if (startNs < 0L || lastPtsUs < 0L) return null
        val elapsedUs = (stopNs - startNs).coerceAtLeast(0L) / 1_000L
        return maxOf(elapsedUs, lastPtsUs + 33_333L)
    }
}
