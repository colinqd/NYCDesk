package com.nycdesk.app.media

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * [MediaGrantGate] 的单测：**这就是「媒体授权关闭时音频/摄像头不启动」那条需求的判据**。
 *
 * 授权是隐私开关。这条测试之所以必须存在：启停如果散落在 UI 回调里，任何一处忘了判
 * 授权，用户看到的就是「开关关着，但系统的录音/相机指示器亮着」——那是最难解释的一类缺陷。
 */
class MediaGrantGateTest {

    private val switches = mutableListOf<Pair<MediaStream, Boolean>>()

    private fun newGate() = MediaGrantGate { stream, enabled -> switches += stream to enabled }

    @Test
    fun defaultGrantsAreAllOff() {
        val gate = newGate()
        assertFalse(gate.allows(MediaStream.Audio))
        assertFalse(gate.allows(MediaStream.Camera))
        assertEquals(MediaGrants(), gate.grants)
    }

    @Test
    fun nothingStartsUntilGranted() {
        val gate = newGate()
        gate.update(MediaGrants())
        assertTrue(switches.isEmpty())
    }

    @Test
    fun microphoneGrantStartsAudioOnly() {
        val gate = newGate()
        gate.update(MediaGrants(microphone = true))
        assertEquals(listOf(MediaStream.Audio to true), switches)
        assertTrue(gate.allows(MediaStream.Audio))
        assertFalse(gate.allows(MediaStream.Camera))
    }

    @Test
    fun cameraGrantWithoutMicrophoneNeverStartsAudio() {
        val gate = newGate()
        gate.update(MediaGrants(camera = true))
        assertEquals(listOf(MediaStream.Camera to true), switches)
        assertFalse(gate.allows(MediaStream.Audio))
    }

    @Test
    fun revokingStopsImmediately() {
        val gate = newGate()
        gate.update(MediaGrants(microphone = true, camera = true))
        switches.clear()
        gate.update(MediaGrants())
        assertEquals(listOf(MediaStream.Audio to false, MediaStream.Camera to false), switches)
        assertFalse(gate.allows(MediaStream.Audio))
        assertFalse(gate.allows(MediaStream.Camera))
    }

    @Test
    fun repeatedIdenticalGrantsDoNotRestartAnything() {
        // 页面重建 / 重协商都会把同一份授权再交一遍；重复 start 会让麦克风「咔」一声并丢一块音频。
        val gate = newGate()
        gate.update(MediaGrants(microphone = true))
        switches.clear()
        gate.update(MediaGrants(microphone = true))
        assertTrue(switches.isEmpty())
    }

    @Test
    fun turningOneStreamOffKeepsTheOther() {
        val gate = newGate()
        gate.update(MediaGrants(microphone = true, camera = true))
        switches.clear()
        gate.update(MediaGrants(microphone = false, camera = true))
        assertEquals(listOf(MediaStream.Audio to false), switches)
        assertTrue(gate.allows(MediaStream.Camera))
    }

    @Test
    fun revokeAllTurnsEverythingOff() {
        val gate = newGate()
        gate.update(MediaGrants(microphone = true, camera = true))
        switches.clear()
        gate.revokeAll()
        assertEquals(listOf(MediaStream.Audio to false, MediaStream.Camera to false), switches)
        assertEquals(MediaGrants(), gate.grants)
        gate.revokeAll()
        assertEquals(2, switches.size)
    }

    @Test
    fun streamIdsMatchProtocol() {
        // 流号是协议契约（桌面宿主口径）：0 屏幕、1 摄像头、3 音频（MediaHeader.STREAM_AUDIO）。
        assertEquals(0, MediaStreams.SCREEN)
        assertEquals(1, MediaStreams.CAMERA)
        assertEquals(3, MediaStreams.AUDIO)
        assertEquals(MediaStreams.AUDIO, MediaStream.Audio.streamId)
        assertEquals(MediaStreams.CAMERA, MediaStream.Camera.streamId)
        assertEquals(MediaHeader.STREAM_AUDIO, MediaStreams.AUDIO)
    }
}
