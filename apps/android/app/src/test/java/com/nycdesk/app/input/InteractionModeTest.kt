package com.nycdesk.app.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 交互体系 v2 的**判定表**：模式 × 手势 → 动作。
 *
 * 为什么这张表要单独存在：v2 的核心判断是「不要让同一个手势在同一模式下承担两个含义」，
 * 而这句话在代码里体现为 [ModeRouting] 的几个布尔。它们全错也能编译、也能跑，
 * 只有真机上「双指划了不滚」才会暴露。把表逐格钉住，改任何一个格子的含义都会立刻红。
 */
class InteractionModeTest {

    @Test
    fun routingTable_bothModes() {
        // 鼠标模式：单指操作远端、双指恒滚轮、三指滚轮、边缘跟随生效。
        assertTrue(ModeRouting.singleFingerEmitsPointer(InteractionMode.MOUSE))
        assertFalse(ModeRouting.singleFingerPansViewport(InteractionMode.MOUSE))
        assertFalse("鼠标模式双指是滚轮，不是平移（放大后也一样）", ModeRouting.twoFingerPansViewport(InteractionMode.MOUSE))
        assertTrue(ModeRouting.edgeAutoPan(InteractionMode.MOUSE))
        assertTrue(ModeRouting.doubleTapZooms(InteractionMode.MOUSE))
        assertTrue("鼠标模式双击的第二下仍要点远端", ModeRouting.doubleTapClicksRemote(InteractionMode.MOUSE))

        // 导航模式：单指/双指都平移视口，不发鼠标事件，边缘跟随关掉（会和手指抢）。
        assertFalse(ModeRouting.singleFingerEmitsPointer(InteractionMode.NAVIGATE))
        assertTrue(ModeRouting.singleFingerPansViewport(InteractionMode.NAVIGATE))
        assertTrue(ModeRouting.twoFingerPansViewport(InteractionMode.NAVIGATE))
        assertFalse(ModeRouting.edgeAutoPan(InteractionMode.NAVIGATE))
        assertTrue("导航模式里双击缩放仍然可用（本地几何）", ModeRouting.doubleTapZooms(InteractionMode.NAVIGATE))
        assertFalse("导航模式不许误点远端", ModeRouting.doubleTapClicksRemote(InteractionMode.NAVIGATE))
    }

    @Test
    fun threeFingerWheelsInBothModes() {
        // 三指是**无歧义**的滚轮快捷通道：导航模式下平移已有单指与双指两条专用通道，
        // 再让三指也去平移只会让「三指=滚轮」这条心智模型失效。
        assertTrue(ModeRouting.threeFingerWheels(InteractionMode.MOUSE))
        assertTrue(ModeRouting.threeFingerWheels(InteractionMode.NAVIGATE))
    }

    @Test
    fun toggleAndParse() {
        assertEquals(InteractionMode.NAVIGATE, InteractionMode.MOUSE.toggled())
        assertEquals(InteractionMode.MOUSE, InteractionMode.NAVIGATE.toggled())
        assertEquals(InteractionMode.MOUSE, InteractionMode.parse(null))
        assertEquals(InteractionMode.MOUSE, InteractionMode.parse("garbage"))
        assertEquals(InteractionMode.NAVIGATE, InteractionMode.parse("NAVIGATE"))
    }

    @Test
    fun modeChangeCancelsInFlightGesture() {
        // 切模式等于换语义：进行中的判定必须作废，否则「刚切过去的那一下」会用旧模式解释。
        val tracker = TouchGestureTracker()
        tracker.down(100f, 100f, 0L)
        tracker.move(180f, 100f)
        tracker.mode = InteractionMode.NAVIGATE
        assertEquals(0, tracker.pointerCount)
        assertEquals(GestureVerdict.IDLE, tracker.diag().verdict)
        assertEquals(GestureChannel.NONE, tracker.diag().channel)
    }
}
