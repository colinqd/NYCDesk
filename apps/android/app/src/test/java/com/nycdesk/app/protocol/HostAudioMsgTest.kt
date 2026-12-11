package com.nycdesk.app.protocol

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 被控端外放静音（schema_rev 29，COL-255）的线上口径。
 *
 * 守三件事：
 *  1. 请求的判别键是 `action` 取 HostAudioAction 的值（ControlAction 是另一组，不相交）；
 *  2. 回包的判别键是 `muted`（全协议唯一），**不能**只看 `ok` —— lock_screen_ack 也带 ok；
 *  3. 回包里的 muted 是**真实状态**，与请求方向无关：请求 Mute 而回 muted=false 是合法的一条，
 *     界面必须照它显示（这就是"不做乐观置位"的另一半）。
 */
class HostAudioMsgTest {

    @Test
    fun request_wireHasActionAndSeqOnly() {
        val root = Json.parse(HostAudioMsg.request(muted = true, seq = 7L)) as Map<*, *>
        assertEquals("Mute", root.str("action"))
        assertEquals(7L, root.long("seq"))
        // 请求不带 muted / ok：它们是回包侧的键（native 侧 IsHostAudioJson 用同一判据）。
        assertFalse(root.containsKey("muted"))
        assertFalse(root.containsKey("ok"))

        val unmute = Json.parse(HostAudioMsg.request(muted = false, seq = 8L)) as Map<*, *>
        assertEquals("Unmute", unmute.str("action"))
    }

    @Test
    fun state_parsedByMutedKey() {
        val text = """{"seq":3,"ok":true,"muted":true}"""
        val inbound = RemoteControlInbound.parse(text)
        assertTrue(inbound is RemoteControlInbound.HostAudioState)
        val state = inbound as RemoteControlInbound.HostAudioState
        assertEquals(3L, state.seq)
        assertTrue(state.ok)
        assertTrue(state.muted)
        assertFalse(state.unsupported)
    }

    @Test
    fun state_unsupportedIsSeparateFromFailed() {
        val unsupported = RemoteControlInbound.parse(
            """{"seq":0,"ok":false,"muted":false,"error_code":"HOST_AUDIO_UNSUPPORTED","message":"no backend"}""",
        ) as RemoteControlInbound.HostAudioState
        assertTrue(unsupported.unsupported)
        // muted 仍然是"现在到底怎样"：失败回包也必须带它。
        assertFalse(unsupported.muted)

        val failed = RemoteControlInbound.parse(
            """{"seq":4,"ok":false,"muted":false,"error_code":"HOST_AUDIO_FAILED"}""",
        ) as RemoteControlInbound.HostAudioState
        assertFalse(failed.unsupported)
    }

    @Test
    fun state_doesNotCollideWithLockOrPrivacyAck() {
        // lock_screen_ack 带 action+ok，不带 muted：不许被读成静音回包。
        val lockAck = """{"action":"LockScreen","seq":5,"ok":true}"""
        val parsedLock = RemoteControlInbound.parse(lockAck)
        assertFalse(parsedLock is RemoteControlInbound.HostAudioState)
        // unlock_ack 同样带 action：取值是 ControlAction 的，不是 HostAudioAction 的。
        val unlockAck = """{"action":"Unlock","seq":6,"ok":true}"""
        assertFalse(RemoteControlInbound.parse(unlockAck) is RemoteControlInbound.HostAudioState)
        // 没有 muted 的任意帧都不该被认成这条。
        assertNull(HostAudioMsg.parseState(mapOf("seq" to 1, "ok" to true)))
    }
}
