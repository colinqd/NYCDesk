package com.nycdesk.app.media

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class Mp4RecordingTimelineTest {
    @Test
    fun `starts at zero and follows local elapsed time rather than remote PTS`() {
        val timeline = Mp4RecordingTimeline()

        assertEquals(0L, timeline.nextPresentationTimeUs(5_000_000_000L))
        assertEquals(33_000L, timeline.nextPresentationTimeUs(5_033_000_000L))
        assertEquals(66_000L, timeline.nextPresentationTimeUs(5_066_000_000L))
        assertEquals(10_000_000L, timeline.endPresentationTimeUs(15_000_000_000L))
    }

    @Test
    fun `a long static interval remains part of the MP4 duration`() {
        val timeline = Mp4RecordingTimeline()

        timeline.nextPresentationTimeUs(1_000_000_000L)
        timeline.nextPresentationTimeUs(1_033_000_000L)

        // No more frames arrive while the remote desktop remains static for almost 10 seconds.
        assertEquals(10_000_000L, timeline.endPresentationTimeUs(11_000_000_000L))
    }

    @Test
    fun `repeated or backwards arrival timestamps remain strictly increasing`() {
        val timeline = Mp4RecordingTimeline()
        assertEquals(0L, timeline.nextPresentationTimeUs(10_000_000L))
        assertEquals(1_000L, timeline.nextPresentationTimeUs(10_000_000L))
        assertEquals(2_000L, timeline.nextPresentationTimeUs(9_000_000L))
        assertEquals(3_000L, timeline.nextPresentationTimeUs(8_000_000L))
    }

    @Test
    fun `a recording with no accepted IDR has no timeline or EOS timestamp`() {
        val timeline = Mp4RecordingTimeline()
        assertEquals(false, timeline.started)
        assertEquals(-1L, timeline.lastPresentationTimeUs)
        assertNull(timeline.endPresentationTimeUs(10_000_000_000L))
    }

    @Test
    fun `short recordings still give the final sample a positive duration`() {
        val timeline = Mp4RecordingTimeline()
        timeline.nextPresentationTimeUs(1_000_000_000L)
        assertEquals(33_333L, timeline.endPresentationTimeUs(1_001_000_000L))
    }
}
