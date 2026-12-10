package com.nycdesk.app.view

import java.io.File
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 启动时的屏幕方向（COL-247，用户 2026-12-10：「每次启动应该自动恢复竖屏，不要保留上次退出状态」）。
 *
 * 本模块没有 instrumentation / Robolectric（测试依赖只有 junit），Activity 起不来，所以
 * 「方向偏好还在不在 prefs 里」用源码形状断言 —— 有人把落盘或读回加回来，这里立刻变红。
 * 判定本身在 [OrientationState.launchRequest]（纯 Kotlin，见 OrientationStateTest）。
 *
 * 两半都要断言：一半证明坏的（落盘）不在了，一半证明好的（启动扳回竖屏）确实存在 ——
 * 只有前者的话，一个把方向相关代码整段删掉的版本也能让它变绿。
 */
class LaunchOrientationTest {

    private val mainActivity: String by lazy {
        val file = File("src/main/java/com/nycdesk/app/MainActivity.kt")
        assertTrue("找不到源文件：${file.absolutePath}", file.isFile)
        file.readText()
    }

    @Test
    fun orientationPreferenceIsNotPersistedAcrossLaunches() {
        assertFalse(
            "方向偏好不许落盘：上次退出时的横屏会让下次启动还是横屏（COL-247）",
            mainActivity.contains("KEY_ORIENTATION"),
        )
        assertFalse(
            "prefs 读回的那条路要整条删掉，不是停用",
            mainActivity.contains("loadOrientation"),
        )
    }

    @Test
    fun coldStartSnapsToPortraitThenHandsRotationBackToTheSystem() {
        assertTrue(
            "冷启动要显式把方向扳回竖屏",
            mainActivity.contains("snapLaunchToPortrait()"),
        )
        assertTrue(
            "扳回竖屏落地后立刻撤销，否则会话中把手机横过来就转不动（不许一刀锁死）",
            mainActivity.contains("releaseLaunchSnap(newConfig)"),
        )
    }
}
