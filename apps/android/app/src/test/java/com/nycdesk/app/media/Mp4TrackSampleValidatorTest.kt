package com.nycdesk.app.media

import com.nycdesk.app.files.Mp4TrackSampleValidator

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class Mp4TrackSampleValidatorTest {
    @Test
    fun `accepts a complete monotonic track beginning with a sync sample`() {
        val validator = Mp4TrackSampleValidator(expectedSamples = 3, expectedDurationUs = 100_000L)

        assertNull(validator.accept(120, 0L, isSyncSample = true))
        assertNull(validator.accept(80, 33_333L, isSyncSample = false))
        assertNull(validator.accept(75, 66_666L, isSyncSample = false))
        assertEquals(3L, validator.sampleCount)
        assertNull(validator.finish(100_000L))
    }

    @Test
    fun `rejects a track whose first sample is not a sync sample`() {
        val validator = Mp4TrackSampleValidator(expectedSamples = 1, expectedDurationUs = 33_333L)

        assertTrue(validator.accept(120, 0L, isSyncSample = false).orEmpty().contains("同步关键帧"))
    }

    @Test
    fun `rejects duplicate or backwards presentation timestamps`() {
        val validator = Mp4TrackSampleValidator(expectedSamples = 3, expectedDurationUs = 66_666L)

        assertNull(validator.accept(120, 0L, isSyncSample = true))
        assertTrue(validator.accept(80, 0L, isSyncSample = false).orEmpty().contains("未严格递增"))
    }

    @Test
    fun `rejects a truncated track with fewer samples than were written`() {
        val validator = Mp4TrackSampleValidator(expectedSamples = 3, expectedDurationUs = 100_000L)

        assertNull(validator.accept(120, 0L, isSyncSample = true))
        assertNull(validator.accept(80, 33_333L, isSyncSample = false))
        assertTrue(validator.finish(100_000L).orEmpty().contains("数量不符"))
    }

    @Test
    fun `rejects empty samples and zero duration`() {
        val validator = Mp4TrackSampleValidator(expectedSamples = 1, expectedDurationUs = 33_333L)

        assertTrue(validator.accept(0, 0L, isSyncSample = true).orEmpty().contains("空样本"))

        val complete = Mp4TrackSampleValidator(expectedSamples = 1, expectedDurationUs = 33_333L)
        assertNull(complete.accept(120, 0L, isSyncSample = true))
        assertTrue(complete.finish(0L).orEmpty().contains("时长为 0"))
    }

    @Test
    fun `rejects a container duration shorter than the recorded interval`() {
        val validator = Mp4TrackSampleValidator(expectedSamples = 1, expectedDurationUs = 10_000_000L)

        assertNull(validator.accept(120, 0L, isSyncSample = true))
        assertTrue(validator.finish(8_000_000L).orEmpty().contains("短于录制区间"))
    }
}
