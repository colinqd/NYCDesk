package com.nycdesk.app.media

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * KeyframeGate 的单测：**这就是「surface 重建之后画面继续黑」那条缺陷的判据**。
 *
 * 真机实测（reports/evidence/realdevice/20261127/screen-loss/recovery/）：切后台回来、
 * 解码器按新 surface 重建之后，喂进去的第一帧是
 * `first input queued: bytes=515 keyframe=false frameId=654` —— 没有 IDR，MediaCodec
 * 解不出任何可显示的画面，于是「重建成功」和「用户看到画面」之间差着一整个 GOP。
 */
class KeyframeGateTest {

    @Test
    fun dropsDeltaFramesUntilKeyframe() {
        val gate = KeyframeGate()
        assertFalse(gate.allows(keyframe = false))
        assertFalse(gate.allows(keyframe = false))
        assertEquals(2, gate.dropped())
        assertFalse(gate.aligned())

        assertTrue(gate.allows(keyframe = true))
        assertTrue(gate.aligned())
        assertEquals(2, gate.dropped())
    }

    @Test
    fun passesEverythingAfterAlignment() {
        val gate = KeyframeGate()
        assertTrue(gate.allows(keyframe = true))
        assertTrue(gate.allows(keyframe = false))
        assertTrue(gate.allows(keyframe = false))
        assertEquals(0, gate.dropped())
    }

    @Test
    fun keyframeAsFirstFrameCostsNothing() {
        // 新会话的第一帧本来就是 IDR（对端在 Start 之后强制一个），不该被这条闸门拖慢
        val gate = KeyframeGate()
        assertTrue(gate.allows(keyframe = true))
        assertEquals(0, gate.dropped())
    }

    @Test
    fun givesUpAfterMaxSkipSoAStreamWithoutIdrStillRenders() {
        // 对端万一从不产生 IDR：等到阈值就放行，退化成本次改动之前的行为（可能花屏，但不会永黑）
        val gate = KeyframeGate(maxSkip = 3)
        repeat(3) { assertFalse(gate.allows(keyframe = false)) }
        assertTrue(gate.allows(keyframe = false))
        assertTrue(gate.aligned())
        assertEquals(3, gate.dropped())
    }
}
