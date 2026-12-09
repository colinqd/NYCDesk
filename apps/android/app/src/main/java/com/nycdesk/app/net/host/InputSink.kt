package com.nycdesk.app.net.host

/**
 * 被控端的输入落地端（接口由会话宿主定义，注入实现由 input 层提供）。
 *
 * 接口里刻意没有任何 Android 类型：会话宿主把协议帧翻成这五个调用，注入方决定用无障碍
 * 手势、`ACTION_SET_TEXT` 还是别的方式落地。坐标单位与按钮编号属于**契约**，见
 * [HostInput] 的说明——实现方与宿主必须读同一份口径，否则「点得到但点偏了」这类问题
 * 会以"看起来都成功"的形态活很久。
 */
interface InputSink {

    fun isReady(): Boolean

    /** 不可用时的原因（要能直接显示给用户，例如「无障碍服务未开启」）。 */
    fun notReadyReason(): String?

    fun onPointer(action: Int, x: Float, y: Float, button: Int, deltaX: Float, deltaY: Float)

    fun onKey(action: Int, keysym: Int, text: String?)

    fun onWheel(deltaX: Int, deltaY: Int)

    /** 释放所有按下的键（断开时必须调用，否则手机上会留下按住的键）。 */
    fun releaseAll()
}
