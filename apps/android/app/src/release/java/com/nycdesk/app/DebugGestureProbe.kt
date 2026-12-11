package com.nycdesk.app

import android.app.Activity
import android.widget.EditText
import android.view.View
import com.nycdesk.app.view.InputPadView

/**
 * 调试手势注入通道 —— **release 源集**（生产二进制里没有这条路径）。
 *
 * 真实实现在 `src/debug/`：它把 adb 广播翻成真实的 MotionEvent 喂给输入板，
 * 用来验收双指手势（滚轮/捏合）—— `adb shell input` 只能发单指，本机没有 root。
 * 那份代码**不进 release 构建**，所以生产包里既没有这条注入路径、也没有那个 A/B 开关，
 * 而不是"存在但被 `isDebuggable` 挡着"（那种判据只要有一处判错就是生产事故）。
 *
 * 这套源集分工与 `net/DevTrust` 完全一样，main 侧的调用点因此一行都不用改。
 */
object DebugGestureProbe {
    /** 验收 A/B 的旁路开关。生产构建里没有任何写点，恒为 false。 */
    @Volatile
    var localTransformOff: Boolean = false
        private set

    /** 生产构建不注册任何广播接收者：参数只为与 debug 源集保持同一签名。 */
    @Suppress("UNUSED_PARAMETER", "LongParameterList")
    fun attach(
        activity: Activity,
        padProvider: () -> InputPadView?,
        fieldProvider: () -> EditText? = { null },
        resetProvider: (() -> Unit)? = null,
        toolbarProvider: () -> View? = { null },
        chipProvider: () -> View? = { null },
        panelProvider: () -> View? = { null },
        zoomProvider: ((String) -> Unit)? = null,
        sensitivityProvider: ((Int) -> Unit)? = null,
        statsProvider: (() -> String)? = null,
    ) = Unit

    /** 同上：生产构建没有「发送」探针动作，签名为与 debug 源集对齐而存在。 */
    @Suppress("UNUSED_PARAMETER")
    fun bindSend(action: () -> Unit) = Unit
}
