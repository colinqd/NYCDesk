package com.nycdesk.app.media

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

/**
 * 解码输出尺寸解析的单测。
 *
 * 覆盖意义：这是「画面比例对不对」的源头。crop rect 是闭区间（MediaCodec 文档给出的算法
 * 就是 `right - left + 1`），算成半开区间会让 1080p 被当成 1079 行——比例差千分之一，
 * 单帧看不出来，但落点会稳定偏一点。
 */
class VideoSizeTest {

    @Test
    fun `没有 crop 时用 format 宽高`() {
        assertEquals(VideoSize(1920, 1080), VideoSizeResolver.resolve(1920, 1080, null))
    }

    @Test
    fun `有 crop 时按闭区间算尺寸`() {
        // 1080p 被解码器对齐到 1088 行：可见区域是 0..1079（含），不是 0..1088。
        val crop = CropRect(left = 0, top = 0, right = 1919, bottom = 1079)
        assertEquals(VideoSize(1920, 1080), VideoSizeResolver.resolve(1920, 1088, crop))
    }

    @Test
    fun `crop 有偏移时按差值算`() {
        val crop = CropRect(left = 4, top = 2, right = 1919, bottom = 1077)
        assertEquals(VideoSize(1916, 1076), VideoSizeResolver.resolve(1920, 1088, crop))
    }

    @Test
    fun `crop 自相矛盾时退回 format 宽高`() {
        // 右边界在左边界左边：任何取值都是垃圾，退回 format 至少画面还在。
        val bad = CropRect(left = 100, top = 0, right = 99, bottom = 1079)
        assertEquals(VideoSize(1920, 1088), VideoSizeResolver.resolve(1920, 1088, bad))
    }

    @Test
    fun `负偏移的 crop 视为无效`() {
        val bad = CropRect(left = -1, top = 0, right = 1919, bottom = 1079)
        assertEquals(VideoSize(1920, 1088), VideoSizeResolver.resolve(1920, 1088, bad))
    }

    @Test
    fun `format 与 crop 都不可用时返回 null`() {
        assertNull(VideoSizeResolver.resolve(0, 0, null))
        assertNull(VideoSizeResolver.resolve(-1, 1080, null))
        assertNull(VideoSizeResolver.resolve(1920, 0, CropRect(10, 0, 5, 100)))
    }
}
