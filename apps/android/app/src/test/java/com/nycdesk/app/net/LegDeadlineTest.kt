package com.nycdesk.app.net

import org.junit.Assert.assertEquals
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.IOException

/**
 * 一条拨号动作的硬截止（[LegDeadline]，COL-243）。
 *
 * 为什么必须有：打洞那条腿串着 STUN 候选链、端点交换、打洞状态机、可靠流首片 —— 每段有
 * 自己的预算，合起来却没有上限。现场就停在「正在尝试打洞」上不动，宿主一秒都收不到包。
 */
class LegDeadlineTest {

    /** 一个"晚到也要被关掉"的产物替身（真产物是 java.net.Socket）。 */
    private class Product {
        var closed = false
        var closeCount = 0
        fun close() {
            closed = true
            closeCount += 1
        }
    }

    /** 预算内就有结论：原样交回，不关。 */
    @Test
    fun returnsTheProductInsideTheBudget() {
        val product = Product()
        val got = LegDeadline.await(1_000, LegDeadline.STAGE_CHANNEL, { product }) { it.close() }
        assertSame(product, got)
        assertEquals(0, product.closeCount)
    }

    /**
     * 到点没有结论：抛 [LegDeadline.Expired]；晚到的产物由后台线程关掉（不留半开 socket）。
     *
     * 怎么让它红过：把 `settled.await(budgetMs, …)` 换成无超时的 `await()`，用例会挂住；
     * 删掉 `abandoned` 分支，第三条断言（晚到的产物被关掉）红。
     */
    @Test
    fun expiresAndClosesTheLateProduct() {
        val product = Product()
        var threw = false
        try {
            LegDeadline.await(50, LegDeadline.STAGE_PUNCH_HANDOFF, {
                Thread.sleep(300)
                product
            }) { it.close() }
        } catch (e: LegDeadline.Expired) {
            threw = true
            assertEquals(50L, e.budgetMs)
            assertEquals("失败的那一条腿要跟着异常走，界面才知道卡在打洞还是打洞交接", LegDeadline.STAGE_PUNCH_HANDOFF, e.stage)
        }
        assertTrue("预算到点必须抛 Expired", threw)
        // 等那个后台线程把晚到的产物关掉（它睡 300ms）。
        val deadline = System.currentTimeMillis() + 2_000
        while (!product.closed && System.currentTimeMillis() < deadline) {
            Thread.sleep(10)
        }
        assertTrue("晚到的产物必须被关掉，否则留下一条半开 socket", product.closed)
    }

    /** 拨号本身的失败原样冒出来（分类留给 SessionPath.isConnectivityFailure 那条判据）。 */
    @Test
    fun propagatesTheFailure() {
        val original = IOException("punch failed")
        var caught: Throwable? = null
        try {
            LegDeadline.await(1_000, LegDeadline.STAGE_PUNCH, { throw original }) { }
        } catch (e: Throwable) {
            caught = e
        }
        assertSame(original, caught)
    }
}
