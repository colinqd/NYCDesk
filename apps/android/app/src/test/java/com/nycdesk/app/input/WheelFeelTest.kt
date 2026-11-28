package com.nycdesk.app.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 滚轮手感换算的纯函数单测。
 *
 * 这里钉的是**锚点与形状**（400dp/s → 40dp、翻倍 → 减半、封顶 10dp；惯性按 e^(-t/τ) 衰减、
 * 600ms 与 10 格封顶），真机只验「同一段动作慢划与快划的格数不同、甩一下会继续走」。
 */
class WheelFeelTest {

    // ---------- 速度 → 步长 ----------

    @Test
    fun speed_microAdjustKeepsFortyDpPerNotch() {
        // 慢速（含完全静止）必须与改造前逐位一致：40dp 一格，这是真机调出来的微调手感。
        assertEquals(WheelFeel.SLOW_STEP_DP, WheelFeel.stepDpForSpeed(0f), 1e-4f)
        assertEquals(WheelFeel.SLOW_STEP_DP, WheelFeel.stepDpForSpeed(200f), 1e-4f)
        assertEquals(WheelFeel.SLOW_STEP_DP, WheelFeel.stepDpForSpeed(400f), 1e-4f)
    }

    @Test
    fun speed_doublingHalvesTheStep() {
        assertEquals(20f, WheelFeel.stepDpForSpeed(800f), 1e-4f)
        assertEquals(10f, WheelFeel.stepDpForSpeed(1600f), 1e-4f)
        // 双曲线对每一档都成立：1600 的一半速度 = 20dp，800 的两倍速度 = 10dp。
        assertEquals(13.333f, WheelFeel.stepDpForSpeed(1200f), 1e-2f)
    }

    @Test
    fun speed_isCappedAtTenDpAndNeverCoarserThanForty() {
        assertEquals(10f, WheelFeel.stepDpForSpeed(5000f), 1e-4f)
        assertEquals(10f, WheelFeel.stepDpForSpeed(1e9f), 1e-4f)
        // 负速度/NaN 这类坏输入回落到慢速档，不许给出 NaN 步长（NaN 会让整条手势一个包都不发）。
        assertEquals(40f, WheelFeel.stepDpForSpeed(-100f), 1e-4f)
        assertEquals(40f, WheelFeel.stepDpForSpeed(Float.NaN), 1e-4f)
    }

    @Test
    fun speed_stepIsMonotonicallyNonIncreasing() {
        var previous = WheelFeel.stepDpForSpeed(0f)
        var speed = 0f
        while (speed < 4000f) {
            val step = WheelFeel.stepDpForSpeed(speed)
            assertTrue("步长必须随速度单调不减（速度=$speed 时 $step > $previous）", step <= previous + 1e-4f)
            previous = step
            speed += 37f
        }
    }

    @Test
    fun multiplier_isUnitFree() {
        // 同一段手指动作，density 不同不该改变倍率：1100px/s 配 110px 的慢速步长
        // 等价于 400px/s 配 40px —— 两者都是 400dp/s。
        assertEquals(1f, WheelFeel.stepMultiplier(1100f, 110f), 1e-4f)
        assertEquals(0.5f, WheelFeel.stepMultiplier(2200f, 110f), 1e-4f)
        assertEquals(0.5f, WheelFeel.stepMultiplier(800f, 40f), 1e-4f)
        // 没给步长/速度为 0：按慢速处理（不细化），绝不返回 0 让「格数 = 位移/0」。
        assertEquals(1f, WheelFeel.stepMultiplier(999f, 0f), 1e-4f)
        assertEquals(1f, WheelFeel.stepMultiplier(0f, 40f), 1e-4f)
    }

    // ---------- 两轴优先 ----------

    @Test
    fun axis_clearlyDominantSideWinsAlone() {
        // 横向位移明显大于纵向：只走 hwheel（远端 Chrome 会两轴一起吃，表现为斜着飘）。
        assertEquals(WheelFeel.Axis.HORIZONTAL, WheelFeel.axisOf(120f, 20f))
        assertEquals(WheelFeel.Axis.VERTICAL, WheelFeel.axisOf(20f, 120f))
        // 45° 斜划与轻微偏斜都仍算「两轴」：真实斜滚不该被吞掉一轴。
        assertEquals(WheelFeel.Axis.BOTH, WheelFeel.axisOf(120f, 120f))
        assertEquals(WheelFeel.Axis.BOTH, WheelFeel.axisOf(100f, 70f))
        assertEquals(WheelFeel.Axis.HORIZONTAL, WheelFeel.axisOf(-150f, 5f))
        assertEquals(WheelFeel.Axis.BOTH, WheelFeel.axisOf(0f, 0f))
    }

    // ---------- 抬手惯性 ----------

    @Test
    fun inertia_belowThresholdOrNoTimeIsZero() {
        // 轻放（速度不到门槛）不该继续滚：慢速挪完抬手，内容应当立刻停住。
        assertEquals(0, WheelFeel.inertiaNotches(0f, 300L))
        assertEquals(0, WheelFeel.inertiaNotches(399f, 600L))
        // 时间为 0 或负（调用方还没走时间）不发格。
        assertEquals(0, WheelFeel.inertiaNotches(2000f, 0L))
        assertEquals(0, WheelFeel.inertiaNotches(2000f, -5L))
    }

    @Test
    fun inertia_growsMonotonicallyAndDecelerates() {
        var previous = 0
        for (ms in 0..600 step 25) {
            val notches = WheelFeel.inertiaNotches(600f, ms.toLong())
            assertTrue("惯性格数不许回退（t=$ms 时 $notches < $previous）", notches >= previous)
            previous = notches
        }
        // 前 300ms 的增量必须大于后 300ms：这就是「衰减」的可观测定义。
        val firstHalf = WheelFeel.inertiaNotches(1200f, 300L) - WheelFeel.inertiaNotches(1200f, 0L)
        val secondHalf = WheelFeel.inertiaNotches(1200f, 600L) - WheelFeel.inertiaNotches(1200f, 300L)
        assertTrue("后半程（$secondHalf）应当明显少于前半程（$firstHalf）", secondHalf < firstHalf)
    }

    @Test
    fun inertia_isDurationCapped() {
        // 600ms 之后一律不再增加：否则表现是「内容自己在那儿滚」。
        assertEquals(
            WheelFeel.inertiaNotches(900f, WheelFeel.INERTIA_MAX_DURATION_MS),
            WheelFeel.inertiaNotches(900f, 5_000L),
        )
    }

    @Test
    fun inertia_isNotchCappedAtOneScreen() {
        // 再猛的甩动也只翻一屏（10 格 ≈ 30 行），否则用户找不回刚才的位置。
        assertEquals(WheelFeel.INERTIA_MAX_NOTCHES, WheelFeel.inertiaNotches(2000f, 600L))
        assertEquals(WheelFeel.INERTIA_MAX_NOTCHES, WheelFeel.inertiaNotches(50_000f, 600L))
    }
}
