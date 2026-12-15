package com.nycdesk.app.view

import android.content.Context
import androidx.test.core.app.ApplicationProvider
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import org.robolectric.annotation.LooperMode

/**
 * 摄像头画布的**构造**（NYCD-263）。
 *
 * 2026-12-14 的事故：画布改成 `TextureView` 时顺手写了 `setBackgroundColor`，而 `TextureView`
 * 明确不支持背景 drawable —— `UnsupportedOperationException`，并且这句在
 * `onCreate → buildControlPage` 的建页路径上，**整个 App 起不来**（用户报「手机端打不开程序」）。
 * 这条路径原先没有任何测试碰过：源码级断言只检查「哪块画布存在」，构造一次都没有跑过。
 *
 * 两条判据缺一不可：
 *  1. 构造本身不抛；
 *  2. 底色落在**父容器**上、`TextureView` 上没有任何背景 —— 只断言「不抛」会让「干脆不设底色」
 *     也变绿，而那样画布在首帧前是透明的（用户看到的是卡片底色，不是"正在等画面"）。
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34])
@LooperMode(LooperMode.Mode.PAUSED)
class CameraCanvasViewTest {

    private fun buildCanvas(): CameraCanvasView =
        CameraCanvasView(
            ApplicationProvider.getApplicationContext<Context>(),
            onSurfaceAvailable = {},
            onSurfaceGone = {},
        )

    @Test
    fun buildsWithoutTouchingTextureViewBackground() {
        val canvas = buildCanvas()

        assertNull(
            "TextureView 上不许有任何背景（setBackgroundDrawable 会抛 UnsupportedOperationException，App 会崩在建页路径上）",
            canvas.textureView.background,
        )
        assertNotNull("底色必须落在父容器上，否则首帧前画布是透明的", canvas.background)
        assertEquals("画布只有一个子 View（那一块 TextureView）", 1, canvas.childCount)
    }
}
