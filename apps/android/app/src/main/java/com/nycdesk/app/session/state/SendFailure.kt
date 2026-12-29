package com.nycdesk.app.session.state

import java.io.IOException

/**
 * 控制帧发送失败的那一步：发出去，或者把异常翻成一句能给用户看的原因。
 *
 * 为什么要单独一个对象而不是直接写在 `MainActivity` 的 catch 里：Activity 没有 JVM 单测，
 * 而"失败之后用户看到什么"恰恰是最容易写错、也最容易被下一次重构悄悄改掉的一句。
 * 放进纯函数，才能用一条用例钉住「控制帧失败 → 会话已断开 + 原因」这条链路。
 *
 * 只处理**控制帧**。输入帧不会走到这里：链路已死时 `SessionClient` 对它们静默丢弃
 * （一次鼠标移动落到死连接上没有语义，而读循环会自己感知断链并结束会话）。
 * 控制帧相反——丢一条就是"用户以为做了、其实没做"（切屏没切过去、隐私屏没盖上），
 * 必须让用户看见，所以那边保留抛 `IOException`。
 */
object ControlSend {

    /**
     * 尝试发一条控制帧。
     *
     * @return null = 已入队；非 null = 失败原因，调用方据此按断线收场
     */
    fun attempt(action: String, send: () -> Unit): String? =
        try {
            send()
            null
        } catch (e: IOException) {
            SendFailureReason.of(action, e)
        }
}

/** 控制帧发送失败的一句话口径：动作名 + 底层原因，直接进断线面板。 */
object SendFailureReason {
    fun of(action: String, e: Throwable): String =
        "$action 发送失败：${e.message ?: e.javaClass.simpleName}"
}
