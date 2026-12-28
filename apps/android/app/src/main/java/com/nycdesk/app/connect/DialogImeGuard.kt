package com.nycdesk.app.connect

import android.view.WindowManager

/**
 * COL-281 规避：添加/编辑被控端对话框存续期的软键盘窗口模式。
 *
 * 冻结的触发序列是「对话框 + IME 同时 resize」：对话框开着时用户点输入框，主窗口与
 * 对话框窗口先后被 adjustResize 压缩，主窗口 BLASTBufferQueue 在这个循环后零产帧
 * （issue COL-281，NYCD-455 归档证据的 11MB 切片）。规避 = 把序列拆开：
 *
 *  * 对话框存续期整窗 [WindowManager.LayoutParams.SOFT_INPUT_ADJUST_NOTHING] ——
 *    IME 覆盖而不压缩窗口，「同时 resize」在开窗期就不成立；
 *  * 关窗**先收 IME**，再恢复 [WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE]
 *    —— 恢复那一刻不再有第二个窗口参与 resize。
 *
 * 顺序就是规避本身：先恢复后收 IME 等于没修，所以动作先后由这里唯一决定，单测钉死。
 */
@Suppress("DEPRECATION") // adjustResize/adjustNothing 常量在 API 30+ 弃用，但本项目清单仍登记 adjustResize（最小改动的规避）。
class DialogImeGuard(private val hideIme: () -> Unit, private val setMode: (Int) -> Unit) {
    /** 对话框已开（`dialog.show()` 之后）：切 ADJUST_NOTHING，IME 不再压缩窗口。 */
    fun onShown() {
        setMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_NOTHING)
    }

    /** 关窗路径（保存 / 取消 / 返回都汇到这里）：先收 IME，再恢复整窗的 ADJUST_RESIZE。 */
    fun onDismissed() {
        hideIme()
        setMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE)
    }
}
