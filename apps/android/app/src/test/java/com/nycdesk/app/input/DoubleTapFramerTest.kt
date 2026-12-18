package com.nycdesk.app.input

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 双击第二下判定（DESK-05）：第二下省掉定位帧，Windows 才能在第一下的确切位置上
 * 看到连续 down…down，合成双击。
 *
 * 判定有两条触发路：手势层的 fromDoubleTap（信任），与「同按键、窗口内、落点差 ≤ 容差」
 * 的自判定（鼠标面板/锁存路径没有手势标注）。
 */
class DoubleTapFramerTest {
    private val p = { x: Int, y: Int -> NormalizedPoint(x, y) }

    /** 手势层标注：直接信任，落点差再大也是双击的第二下（tapSlop 折算到协议坐标更大）。 */
    @Test
    fun fromDoubleTapFlagIsTrustedRegardlessOfDistance() {
        val framer = DoubleTapFramer()
        assertFalse(framer.onDown("Left", p(5000, 5000), 1000L, false))
        // 落点差 300（≈57px@1920）远超自判定容差，但手势层说这是双击 → 信它。
        assertTrue(framer.onDown("Left", p(5300, 5000), 1200L, true))
    }

    /** 自判定：同按键、间隔 ≤500ms、落点差 ≤150 → 第二下是双击。 */
    @Test
    fun sameSpotQuickRepeatIsDoubleTapSecondDown() {
        val framer = DoubleTapFramer()
        assertFalse(framer.onDown("Left", p(5000, 5000), 1000L, false))
        assertTrue("间隔 240ms、差 20：同一图标上的手抖", framer.onDown("Left", p(5020, 5010), 1240L, false))
    }

    /** 间隔超过 Windows 默认 GetDoubleClickTime（500ms）→ 不是双击。 */
    @Test
    fun slowRepeatIsNotDoubleTap() {
        val framer = DoubleTapFramer()
        assertFalse(framer.onDown("Left", p(5000, 5000), 1000L, false))
        assertFalse(framer.onDown("Left", p(5000, 5000), 1600L, false))
    }

    /** 落点差超过容差（150）→ 不是双击：那是两个不同的目标。 */
    @Test
    fun farApartRepeatIsNotDoubleTap() {
        val framer = DoubleTapFramer()
        assertFalse(framer.onDown("Left", p(5000, 5000), 1000L, false))
        assertFalse(framer.onDown("Left", p(5200, 5000), 1200L, false))
    }

    /** 不同按键不并成双击：参照是最近一次按下（不分按键），换键之后的按下不是重复。 */
    @Test
    fun differentButtonIsNotDoubleTap() {
        val framer = DoubleTapFramer()
        assertFalse(framer.onDown("Left", p(5000, 5000), 1000L, false))
        assertFalse(framer.onDown("Right", p(5000, 5000), 1100L, false))
        // 之后的左键按下参照的是刚才的右键按下：按键不同，不算双击的第二下。
        assertFalse(framer.onDown("Left", p(5000, 5000), 1200L, false))
    }

    /** 每次按下都会更新参照：两次慢速点击不会让第三次「继承」第一次的坐标。 */
    @Test
    fun referenceFollowsTheLatestDown() {
        val framer = DoubleTapFramer()
        assertFalse(framer.onDown("Left", p(5000, 5000), 0L, false))
        assertFalse(framer.onDown("Left", p(7000, 7000), 600L, false))   // 慢速，另起一次
        assertTrue("与最近一次按下（7000）比对，而不是与 5000", framer.onDown("Left", p(7010, 7000), 700L, false))
    }

    /** 首次按下永远不是双击（没有参照）。 */
    @Test
    fun firstDownIsNeverARepeat() {
        val framer = DoubleTapFramer()
        assertFalse(framer.onDown("Left", p(5000, 5000), 0L, false))
    }
}
