package com.nycdesk.app.net

import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 活性预算的时钟（[ActiveBudget]，COL-259）。
 *
 * `MainActivity` 在 onStop / onStart 里 pause / resume；这里直接钉住时钟本身的两条规矩：
 * 暂停期间**冻结**（不是先涨着、回来再扣），恢复之后继续走。
 *
 * 怎么让它红过：把 `nowMs()` 的 paused 分支去掉（暂停时照常返回 nanoTime），第一条断言红。
 */
class ActiveBudgetTest {

    @Test
    fun pausedTimeIsFrozenAndResumesAfterwards() {
        Thread.sleep(20)
        val before = ActiveBudget.nowMs()

        ActiveBudget.pause()
        val atPause = ActiveBudget.nowMs()
        Thread.sleep(150)
        val stillPaused = ActiveBudget.nowMs()
        assertTrue(
            "暂停期间时钟必须冻住（$atPause → $stillPaused）：涨着的话后台那段会把预算算满",
            stillPaused - atPause <= 2,
        )

        ActiveBudget.resume()
        Thread.sleep(50)
        val afterResume = ActiveBudget.nowMs()
        assertTrue("恢复之后必须继续走（$stillPaused → $afterResume）", afterResume - stillPaused >= 30)
        assertTrue("累计值不许倒退（$before → $afterResume）", afterResume >= before)

        // 重复 pause / resume 无副作用：时钟仍然单调向前。
        ActiveBudget.resume()
        val idempotent = ActiveBudget.nowMs()
        assertTrue(idempotent >= afterResume)
    }
}
