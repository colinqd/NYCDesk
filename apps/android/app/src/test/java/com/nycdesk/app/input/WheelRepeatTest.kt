package com.nycdesk.app.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 中缝箭头按住节奏的单测。
 *
 * 节奏是纯函数，所以「按住 1s 出几格」这种验收口径可以**逐毫秒断言**，不必在单测里跑定时器：
 * 定时器一进单测就得 sleep，sleep 的精度取决于机器负载，那样的用例只会间歇性红。
 */
class WheelRepeatTest {

    private val up = WheelFeel.NOTCH_UP
    private val down = WheelFeel.NOTCH_DOWN

    // ---------- 点一下 = 一格 ----------

    @Test
    fun tapIsExactlyOneNotch() {
        for (heldMs in listOf(-1L, 0L, 1L, 50L, 150L, 299L)) {
            assertEquals("按住 $heldMs ms 还没到重复门槛，只该出一格", 1, WheelRepeat.notchesHeld(heldMs))
        }
    }

    @Test
    fun holdThresholdIsThreeHundredMs() {
        assertEquals("300ms 是重复的起点", 2, WheelRepeat.notchesHeld(WheelRepeat.HOLD_DELAY_MS))
        assertEquals("300ms 之前不许提前重复", 1, WheelRepeat.notchesHeld(WheelRepeat.HOLD_DELAY_MS - 1))
        assertEquals(
            "300ms + 一个周期之后出第三格",
            3,
            WheelRepeat.notchesHeld(WheelRepeat.HOLD_DELAY_MS + WheelRepeat.REPEAT_PERIOD_MS),
        )
    }

    // ---------- 验收口径：按住 1 秒 ----------

    @Test
    fun oneSecondHoldEmitsAtLeastEightNotches() {
        // 验收原话：「按住 ▲ 约 1s → host 收到 ≥8 条」。
        val notches = WheelRepeat.notchesHeld(1000L)
        assertEquals("300ms 之后每 110ms 一格：1 + 1 + floor(700/110) = 8", 8, notches)
        assertTrue("按住 1s 至少 8 格，实得 $notches", notches >= 8)
    }

    @Test
    fun repeatRateStaysBetweenEightAndTenPerSecond() {
        // 重复阶段里任意起点上取 1 秒窗口：格数必须落在 8–10 之间（8 是「别太慢」，10 是「别飞」）。
        // 窗口必须整段落在 [HOLD_DELAY_MS] 之后：按下头 300ms 本来就不重复。
        for (start in WheelRepeat.HOLD_DELAY_MS..4000L step 37L) {
            val perSecond = WheelRepeat.notchesHeld(start + 1000L) - WheelRepeat.notchesHeld(start)
            assertTrue("起点 ${start}ms 的 1 秒窗口出了 $perSecond 格", perSecond in 8..10)
        }
    }

    @Test
    fun notchesNeverDecreaseWithLongerHold() {
        var previous = WheelRepeat.notchesHeld(0)
        var heldMs = 0L
        while (heldMs <= 5000L) {
            val current = WheelRepeat.notchesHeld(heldMs)
            assertTrue("按住 $heldMs ms 出格数倒退了：$previous → $current", current >= previous)
            previous = current
            heldMs += 5L
        }
    }

    // ---------- 调度用：下一格的绝对时刻 ----------

    @Test
    fun scheduleLandsOnTheSameBoundaryAsTheCount() {
        // 第 emitted 格之后的下一格，必须正好是「格数从 emitted 跳到 emitted+1」的那一刻；
        // 调度方若与计数函数不同步，按住就会时而多一格时而少一格。
        for (emitted in 1..30) {
            val at = WheelRepeat.nextNotchAtMs(emitted)
            assertEquals("$emitted 格之后的一跳算早了", emitted, WheelRepeat.notchesHeld(at - 1))
            assertEquals("$emitted 格之后的一跳算晚了", emitted + 1, WheelRepeat.notchesHeld(at))
        }
    }

    @Test
    fun firstScheduleHopIsTheHoldThreshold() {
        assertEquals(WheelRepeat.HOLD_DELAY_MS, WheelRepeat.nextNotchAtMs(0))
        assertEquals(WheelRepeat.HOLD_DELAY_MS, WheelRepeat.nextNotchAtMs(1))
        assertEquals(WheelRepeat.HOLD_DELAY_MS + WheelRepeat.REPEAT_PERIOD_MS, WheelRepeat.nextNotchAtMs(2))
    }

    // ---------- 方向与协议格宽 ----------

    @Test
    fun directionsUseTheGestureWheelSignConvention() {
        // 手势滚轮的约定是「手指向下 = 内容下移 = 正 delta」（见 TouchGestureTracker.onWheel），
        // 中缝 ▲ 是「向上滚 = 内容下移」，必须与它同号。
        assertEquals("▲ 是正 delta", TouchGestureTracker.DEFAULT_WHEEL_UNIT, WheelFeel.notchDelta(up))
        assertEquals("▼ 是负 delta", -TouchGestureTracker.DEFAULT_WHEEL_UNIT, WheelFeel.notchDelta(down))
        assertEquals("+120 是 Windows 的 WHEEL_DELTA", 120, WheelFeel.notchDelta(up))
    }

    @Test
    fun notchWidthComesFromTheSingleSharedConstant() {
        // 格宽只能有一个来源：手势滚轮那条路上用的 DEFAULT_WHEEL_UNIT。
        assertEquals(TouchGestureTracker.DEFAULT_WHEEL_UNIT, WheelFeel.WHEEL_UNIT)
        assertEquals("两格就是两倍格宽", 240, WheelFeel.notchDelta(up, 2))
        assertEquals("方向 × 格数", -360, WheelFeel.notchDelta(down, 3))
    }
}
