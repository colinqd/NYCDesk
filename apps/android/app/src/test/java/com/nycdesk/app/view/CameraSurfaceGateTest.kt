package com.nycdesk.app.view

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 摄像头解码器的建立/拆除判据（NYCD-198）。
 *
 * 钉住的是 2026-12-09 那个现场：关掉再打开之后 `decoder=false` 且永远等不到画面 ——
 * 因为 Surface 没销毁、`surfaceCreated` 不会再来一次，而解码器已经在关的时候被拆了。
 */
class CameraSurfaceGateTest {

    @Test
    fun `面板可见且 Surface 已有效时即使没有 surfaceCreated 回调也要建解码器`() {
        // 这正是「关掉再打开」那一刻：可见 + Surface 有效 + 没有解码器。
        assertTrue(
            CameraSurfaceGate.shouldLaunch(
                panelVisible = true,
                surfaceValid = true,
                hasDecoder = false,
            ),
        )
    }

    @Test
    fun `已有解码器时复用不重建`() {
        assertFalse(
            "重建会丢 GOP，画面要等下一个 IDR",
            CameraSurfaceGate.shouldLaunch(
                panelVisible = true,
                surfaceValid = true,
                hasDecoder = true,
            ),
        )
    }

    @Test
    fun `面板不可见或 Surface 无效时都不建`() {
        assertFalse(
            CameraSurfaceGate.shouldLaunch(
                panelVisible = false,
                surfaceValid = true,
                hasDecoder = false,
            ),
        )
        assertFalse(
            CameraSurfaceGate.shouldLaunch(
                panelVisible = true,
                surfaceValid = false,
                hasDecoder = false,
            ),
        )
    }

    @Test
    fun `关掉面板就该拆解码器`() {
        assertTrue(CameraSurfaceGate.shouldRelease(panelVisible = false))
        assertFalse(CameraSurfaceGate.shouldRelease(panelVisible = true))
    }
}
