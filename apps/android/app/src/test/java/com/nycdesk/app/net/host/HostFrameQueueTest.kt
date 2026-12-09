package com.nycdesk.app.net.host

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 有界帧队列的背压策略：慢了丢过时画面，但**关键帧优先**。
 *
 * 这条策略是"网络慢"与"用户以为卡死"之间的唯一防线：丢非关键帧只是少一帧，
 * 丢关键帧会让后面的帧全部无法解码。
 */
class HostFrameQueueTest {

    private fun frame(keyframe: Boolean, marker: Long = 0): EncodedFrame = EncodedFrame(
        data = byteArrayOf(marker.toByte()),
        keyframe = keyframe,
        ptsUs = marker,
        width = 16,
        height = 16,
    )

    @Test
    fun `队列满时非关键帧被丢弃并计数`() {
        val queue = HostFrameQueue(capacity = 2)
        assertTrue(queue.offer(frame(false, 1)))
        assertTrue(queue.offer(frame(false, 2)))
        assertFalse("满了以后非关键帧必须丢", queue.offer(frame(false, 3)))

        assertEquals(1L, queue.dropped)
        assertEquals(2, queue.depth)
        assertEquals(2, queue.maxDepth)
    }

    @Test
    fun `队列满时关键帧清空旧的并保留自己`() {
        val queue = HostFrameQueue(capacity = 2)
        queue.offer(frame(false, 1))
        queue.offer(frame(false, 2))

        assertTrue("关键帧必须入队", queue.offer(frame(true, 3)))
        assertEquals(1, queue.depth)
        assertEquals("被清掉的两帧都算丢弃", 2L, queue.dropped)
        val kept = queue.take(50)
        assertNotNull(kept)
        assertTrue(kept!!.keyframe)
    }

    @Test
    fun `take 在超时后返回 null 而不会丢已入队的帧`() {
        val queue = HostFrameQueue(capacity = 4)
        queue.offer(frame(false, 1))
        val first = queue.take(100)
        assertNotNull(first)
        assertNull("空队列取帧只能等到超时", queue.take(30))
    }

    @Test
    fun `关闭后不再接受新帧且唤醒等待方`() {
        val queue = HostFrameQueue(capacity = 2)
        queue.close()
        assertFalse(queue.offer(frame(true, 1)))
        assertNull(queue.take(10))
        assertTrue(queue.isClosed)
    }

    @Test
    fun `容量下限为 1 时仍然能保住关键帧`() {
        val queue = HostFrameQueue(capacity = 1)
        queue.offer(frame(false, 1))
        assertFalse(queue.offer(frame(false, 2)))
        assertTrue(queue.offer(frame(true, 3)))
        assertEquals(1, queue.depth)
        assertTrue(queue.take(20)!!.keyframe)
    }
}
