package com.nycdesk.app.media

/**
 * Incremental validation for the finalized AVC track. It deliberately keeps counters only:
 * long recordings must not require loading every sample into memory.
 */
internal class Mp4TrackSampleValidator(
    private val expectedSamples: Long,
    private val expectedDurationUs: Long,
) {
    var sampleCount: Long = 0
        private set

    private var lastPresentationTimeUs = -1L

    fun accept(sampleSize: Int, presentationTimeUs: Long, isSyncSample: Boolean): String? {
        if (sampleSize <= 0) return "视频轨道包含空样本"
        if (presentationTimeUs < 0L) return "视频样本缺少有效时间戳"
        if (sampleCount == 0L && !isSyncSample) return "首个视频样本不是同步关键帧"
        if (sampleCount > 0L && presentationTimeUs <= lastPresentationTimeUs) {
            return "视频样本时间戳未严格递增"
        }
        sampleCount++
        lastPresentationTimeUs = presentationTimeUs
        return null
    }

    fun finish(durationUs: Long): String? = when {
        sampleCount == 0L -> "无法读取视频样本"
        sampleCount != expectedSamples -> "视频样本数量不符（写入=$expectedSamples，读取=$sampleCount）"
        durationUs <= 0L -> "MP4 视频轨道时长为 0"
        expectedDurationUs > 0L && durationUs + 1_000_000L < expectedDurationUs ->
            "容器时长短于录制区间（容器=$durationUs us，录制=$expectedDurationUs us）"
        else -> null
    }
}
