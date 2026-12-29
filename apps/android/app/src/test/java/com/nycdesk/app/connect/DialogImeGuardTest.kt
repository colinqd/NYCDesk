package com.nycdesk.app.connect

import android.view.WindowManager
import org.junit.Assert.assertEquals
import org.junit.Test

/**
 * COL-281 规避的顺序闸：添加对话框存续期的软键盘窗口模式必须按
 * 「开窗切 ADJUST_NOTHING → 关窗先收 IME 再恢复 ADJUST_RESIZE」执行。
 *
 * 冻结的触发序列是「对话框 + IME 同时 resize」（主窗口 BLASTBufferQueue 循环后零产帧，
 * 见 issue COL-281 与 NYCD-455 归档证据）。规避 = 把这个序列拆开：对话框存续期整窗
 * 不参与 IME resize；关窗先把 IME 收掉，恢复 resize 时不再有第二个窗口参与。
 * 顺序就是规避本身 —— 先恢复后收 IME 等于没修，所以这里钉的是动作的先后。
 */
@Suppress("DEPRECATION")
class DialogImeGuardTest {

    /** 记录守卫实际执行了什么，断言「顺序 + 内容」。 */
    private class Recording {
        val steps = ArrayList<String>()
        val guard = DialogImeGuard(
            hideIme = { steps.add("hide_ime") },
            setMode = { mode ->
                steps.add(
                    when (mode) {
                        WindowManager.LayoutParams.SOFT_INPUT_ADJUST_NOTHING -> "adjust_nothing"
                        WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE -> "adjust_resize"
                        else -> "other:$mode"
                    },
                )
            },
        )
    }

    @Test
    fun `开窗期只切 ADJUST_NOTHING 不动 IME`() {
        val r = Recording()
        r.guard.onShown()
        assertEquals(listOf("adjust_nothing"), r.steps)
    }

    @Test
    fun `关窗先收 IME 再恢复 ADJUST_RESIZE`() {
        val r = Recording()
        r.guard.onShown()
        r.guard.onDismissed()
        assertEquals(
            "恢复 resize 之前必须先把 IME 收掉（顺序就是规避本身）",
            listOf("adjust_nothing", "hide_ime", "adjust_resize"),
            r.steps,
        )
    }

    @Test
    fun `重复开关多轮每轮都完整走收 IME 与恢复`() {
        // 复现序列是「重开 → 直连 → 添加 → 保存 → 连接」×N：第二轮开窗必须从头切
        // ADJUST_NOTHING，关窗必须再次先收 IME —— 顺序闸按轮次全量核对。
        val r = Recording()
        r.guard.onShown()
        r.guard.onDismissed()
        r.guard.onShown()
        r.guard.onDismissed()
        assertEquals(
            listOf(
                "adjust_nothing", "hide_ime", "adjust_resize",
                "adjust_nothing", "hide_ime", "adjust_resize",
            ),
            r.steps,
        )
    }
}
