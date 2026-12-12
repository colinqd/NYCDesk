package com.nycdesk.app.media

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * COL-264 的复现与判据：**锁屏解锁之后不重连，画面必须自己回来**。
 *
 * 现场（.217 / PKT110，0.5.12 `a8ab0b70`，2026-12-11 13:43）：
 * ```
 * 13:43:17.957 video decoder created for new surface      ← 解锁，客户端新建解码器
 * 13:43:21.184 first_frame=none waited_ms=3227 frames=13 decoder=true size=unreported
 * 13:43:33.218 first_frame=none waited_ms=15261 frames=16 decoder=true size=unreported
 * ```
 * 帧在到、解码器在、`size=unreported`（一次 `INFO_OUTPUT_FORMAT_CHANGED` 都没有），
 * 之后用户重连才恢复。三条假设分别在 [surface_replaced_picture_comes_back_by_itself] 与
 * [lost_first_idr_is_reasked_within_three_seconds] 里用构造输入排除：
 *   * ①「CSD 只在会话开始发」：夹取的宿主正是这样（新解码器拿不到参数集 → 永远不出格式）；
 *   * ②「Surface 不可放映时输出被抑制」：假解码器只按「有没有参数集、是不是 IDR」判，
 *     与 Surface 能不能显示无关 —— 它红，说明原因在输入侧，不在放映侧；
 *   * ③「请求没兑现」：单独一条用例把第一颗 IDR 吃掉，看客户端会不会自己再问。
 */
class VideoReceivePathTest {

    /**
     * 核心复现：会话先出过画面 → 锁屏 5 秒（Surface 销毁，帧被丢）→ 解锁拿到新 Surface
     * → **不重连**，3 秒内必须重新上屏。
     */
    @Test
    fun `surface_replaced_picture_comes_back_by_itself`() {
        val lab = RebindLab()
        lab.startSession()
        assertTrue("前置：会话开始时画面必须已经上屏", lab.decoder?.rendered == true)

        lab.lock()
        lab.forcedIdrCarriesParams = false
        // 锁屏的 5 秒里宿主照常发 P 帧（静止桌面：没有新内容，也没有 GOP 边界上的 IDR）。
        repeat(5) { lab.hostPFrame() }

        val requestsBefore = lab.idrRequests.size
        lab.unlock()
        val unlockedAt = lab.nowMs
        assertEquals("解锁必须建一个新解码器，而不是复用绑在旧 Surface 上的那个", 2, lab.decoders.size)
        assertTrue("旧解码器必须被拆掉", lab.decoders.first().closed)
        assertEquals(
            "新解码器起来就要一颗 IDR，不许等首帧超时",
            requestsBefore + 1,
            lab.idrRequests.size,
        )

        assertTrue(
            "解锁后 3 秒内画面必须自己回来（现场是永不回来，只能重连）",
            lab.firstFrameWithin(3),
        )
        // 每一拍推进 1 秒，所以「3 拍之内上屏」与「≤3s」是同一件事；这里把时间也钉一次，
        // 免得以后有人改 tick 的步长却没注意到窗口跟着变了。
        assertTrue("首帧必须落在解锁后 3 秒窗口内", lab.nowMs - unlockedAt <= 3_000L)
        assertNotNull(lab.decoder)
    }

    /**
     * 假设③：新解码器要的那颗 IDR 没兑现（丢了 / 被宿主压掉）。客户端必须按兜底节拍
     * **自己再要**，而不是把首帧等待交给「场景里还会不会有一颗 IDR」。
     *
     * 现场 13:43:21 → 13:43:33 的读数就停在这里：解码器在、帧在到、`first_frame=none` 一直在打。
     */
    @Test
    fun `lost_first_idr_is_reasked_within_three_seconds`() {
        val lab = RebindLab()
        lab.startSession()

        val requestsBefore = lab.idrRequests.size
        lab.lock()
        lab.hostHonoursRequests = false // 这一次请求在链路上没了
        lab.unlock()
        assertEquals("解锁时确实发过一次请求", requestsBefore + 1, lab.idrRequests.size)

        lab.hostHonoursRequests = true // 之后链路正常
        assertTrue(
            "首颗 IDR 丢了必须靠兜底重问补上（现场是再也没问过）",
            lab.firstFrameWithin(3),
        )
        assertTrue("重问至少两次（解锁那次 + 兜底那次）", lab.idrRequests.size >= 2)
    }

    /**
     * 守卫：同一块 Surface 再来一次不许重建、不许重复要 IDR。
     *
     * `SurfaceHolder` 在转屏/布局变化时会重复投递 `surfaceCreated`；每条都建解码器 =
     * 每转一次屏丢一个 GOP，每转一次屏发一颗大 IDR（弱网下就是一次自激励）。
     */
    @Test
    fun `same_surface_does_not_rebuild_or_reask`() {
        val lab = RebindLab()
        lab.startSession()
        val requestsAfterStart = lab.idrRequests.size

        lab.path.onSurfaceReady(lab.surfaceA, lab.nowMs)
        assertEquals("同一块 Surface 不许重建解码器", 1, lab.decoders.size)
        assertEquals("同一块 Surface 不许再要 IDR", requestsAfterStart, lab.idrRequests.size)
    }

    /**
     * 守卫：新会话不许沿用上一场的参数集。
     *
     * 换一台被控端（或同一台换分辨率）之后，上一场那套 SPS 与新码流对不上；拿它 configure
     * 出来的解码器会按错的尺寸/切分解 —— 比「没有参数集」更糟，因为它看起来「成功」了。
     */
    @Test
    fun `new_session_does_not_reuse_previous_parameter_sets`() {
        val lab = RebindLab()
        lab.startSession()
        assertTrue("前置：这一场必须真的学到了参数集", lab.path.stats().hasParameterSets)

        lab.path.release()
        assertTrue("换会话必须把手里的参数集清掉", lab.path.stats().hasParameterSets.not())

        lab.startSession()
        assertTrue(
            "新会话的解码器不许带着上一场的参数集",
            lab.path.stats().decoderHasCsd.not(),
        )
        assertTrue("新会话靠自己的第一颗 IDR 自带参数集出画面", lab.decoder?.rendered == true)
    }

    /**
     * 守卫：先建新 Surface、后拆旧 Surface（真机上这个顺序颠倒过）—— 不许误拆新解码器。
     */
    @Test
    fun `out_of_order_surface_callbacks_keep_the_new_decoder`() {
        val lab = RebindLab()
        lab.startSession()
        lab.lock()
        lab.path.onSurfaceReady(lab.surfaceB, lab.nowMs)
        lab.path.onSurfaceGone(lab.surfaceA)
        assertTrue("新解码器不许被旧 Surface 的 destroyed 拆掉", lab.decoders.last().closed.not())
    }
}
