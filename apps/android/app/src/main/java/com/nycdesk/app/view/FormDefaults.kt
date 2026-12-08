package com.nycdesk.app.view

import com.nycdesk.app.net.DirectTargetBook
import com.nycdesk.app.net.ServerBook

/**
 * 添加/编辑对话框的**初值**（NYCD-186 修复批次）。
 *
 * 为什么单独成一份：新建表单预填「当前服务器 / 当前连接目标」看起来贴心，实际是在每次添加时
 * 把新条目的地址悄悄改成同一个地址；而保存是按地址合并（同地址 = 编辑那一条），于是
 * 「添加」变成了「覆盖上一条」。用户在 `.217` 上的现象就是「下拉只显示一条、添加会覆盖」。
 *
 * 规则只有一句：**新建 = 三个空串；编辑 = 那一条自己的值**。占位提示留在输入框的 hint 上，
 * 不能变成预填文本 —— 预填的文本用户会当成「已经填好了」。
 *
 * 纯 Kotlin，零 `android.*`，JVM 单测直接跑。
 */
object FormDefaults {

    data class ServerFields(
        val name: String,
        val addr: String,
        val pin: String,
    )

    data class DirectFields(
        val name: String,
        val host: String,
        val port: String,
    )

    fun server(existing: ServerBook.Entry?): ServerFields =
        if (existing == null) {
            ServerFields(name = "", addr = "", pin = "")
        } else {
            ServerFields(
                name = existing.name.orEmpty(),
                addr = existing.addr,
                pin = existing.pin.orEmpty(),
            )
        }

    fun directTarget(existing: DirectTargetBook.Entry?): DirectFields =
        if (existing == null) {
            DirectFields(name = "", host = "", port = "")
        } else {
            DirectFields(
                name = existing.name.orEmpty(),
                host = existing.host,
                port = existing.port.toString(),
            )
        }
}
