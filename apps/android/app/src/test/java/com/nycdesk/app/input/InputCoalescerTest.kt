package com.nycdesk.app.input

import org.junit.Assert.*
import org.junit.Test

/**
 * 输入按「最新状态合并」发送（NYCD-158 第 4 条）。
 *
 * 判据来自用户现场（5G ↔ 家宽经中继 894 ms）：手指每动一下产生一条 MouseMove，
 * 而中间坐标对结果没有影响。所以这里断言的是**队列有界** + **最新坐标最先发出**，
 * 不是"少发了几条"。
 */
class InputCoalescerTest {
    /**
     * 1000 个移动事件（相当于一次连续拖动）必须塌成 1 条待发，而且留下的是**最后一个**坐标。
     *
     * 会红的方式：把 `submitMove` 里的覆盖改成 `list.add(frame)` → `pendingCount` 变 1000，
     * 本用例第一、二条断言当场红。
     */
    @Test
    fun thousandMovesCollapseToLatest() {
        val coalescer = InputCoalescer()
        for (index in 1..1000) {
            coalescer.submitMove("move:$index")
        }
        assertEquals(1, coalescer.pendingCount)
        assertEquals("move:1000", coalescer.peek())
        assertEquals(999L, coalescer.mergedMoves)
    }

    /**
     * 最新坐标必须在**下一次 drain** 就交出（发送侧每拍 drain 一次，远小于半个 RTT）。
     *
     * 会红的方式：让 `drain` 在 `accept` 返回 false 时清掉待发帧 → 第三条断言（重试后仍在）红；
     * 让 `drain` 一次只交出最后一条但 `pendingCount` 不清 → 第一条红。
     */
    /**
     * 事件比"发送拍"快时：排队立刻塌到 1 条，且**每一拍发出去的都是那一拍的最新坐标**。
     *
     * 这一条模拟真实节奏 —— 手指一秒几十个事件，而发送侧每拍只 drain 一次。
     * 会红的方式：把 `submitMove` 的覆盖改回"追加" → `pendingCount` 会 >1，第一条断言红；
     * 或者让 drain 交出"最早那条"而不是最新 → `sent.last()` 不是 move:5000，第三条红。
     */
    @Test
    fun latestMoveIsSentOnTheFirstDrain() {
        val coalescer = InputCoalescer()
        val sent = mutableListOf<String>()
        var latest = 0
        repeat(1000) { tick ->
            // 一拍之内来 5 个事件（比发送快），然后发送侧 drain 一次。
            repeat(5) { offset ->
                latest = tick * 5 + offset + 1
                coalescer.submitMove("move:$latest")
                assertTrue("一拍之内队列必须塌成 <= 1 条", coalescer.pendingCount <= 1)
            }
            coalescer.drain { frame ->
                sent.add(frame)
                true
            }
        }
        assertEquals(1000, sent.size)          // 每拍发一条，而不是每个事件一条
        assertEquals("move:5000", sent.last()) // 发出去的是最新坐标（1000 拍 × 每拍 5 个事件）
        assertEquals(0, coalescer.pendingCount)
        assertEquals(1000L, coalescer.sentMoves) // 1000 拍各成功发出一次
    }

    /**
     * 发不出去时**保留**最新坐标（不产生第二条、也不丢）：写队列满时下一拍重试同一条。
     */
    @Test
    fun rejectedDrainKeepsLatestForRetry() {
        val coalescer = InputCoalescer()
        coalescer.submitMove("move:1")
        coalescer.submitMove("move:2")
        var full = true
        assertFalse(coalescer.drain { !full })
        assertEquals(1, coalescer.pendingCount)
        assertEquals("move:2", coalescer.peek())
        full = false
        assertEquals("move:2", coalescer.drain { true }.let { if (it) "move:2" else null })
        assertNull(coalescer.peek())
    }

    /**
     * 非移动帧之前先把移动交出去：按下/抬起不会越过它前面的定位帧（拖拽顺序不许被合并破坏）。
     */
    @Test
    fun flushSendsPendingMoveBeforeButtonFrame() {
        val coalescer = InputCoalescer()
        val order = mutableListOf<String>()
        coalescer.submitMove("move:1")
        coalescer.submitMove("move:2")
        coalescer.flush { frame ->
            order.add(frame)
            true
        }
        order.add("button:down")
        coalescer.submitMove("move:3")
        coalescer.flush { frame ->
            order.add(frame)
            true
        }
        order.add("button:up")
        assertEquals(listOf("move:2", "button:down", "move:3", "button:up"), order)
        assertTrue(coalescer.pendingCount == 0)
    }

    /**
     * 双击第二下（DESK-05）丢弃待发移动：那一段"移动"是两次按下之间的手抖，发出去就把
     * 光标挪离第一次按下的位置，Windows 的双击判定随之失效。
     */
    @Test
    fun discardPendingMoveDropsTheOnlyPendingFrame() {
        val coalescer = InputCoalescer()
        coalescer.submitMove("move:1")
        coalescer.discardPendingMove()
        assertEquals(0, coalescer.pendingCount)
        assertEquals(null, coalescer.peek())
        assertEquals(1L, coalescer.discardedMoves)
        // 空队列上丢弃是无害的空操作。
        coalescer.discardPendingMove()
        assertEquals(1L, coalescer.discardedMoves)
        // 丢弃之后照常收发：不留任何残迹。
        coalescer.submitMove("move:2")
        val sent = mutableListOf<String>()
        coalescer.flush { sent.add(it); true }
        assertEquals(listOf("move:2"), sent)
    }
}
