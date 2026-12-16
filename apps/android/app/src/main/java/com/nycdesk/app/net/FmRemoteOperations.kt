package com.nycdesk.app.net

import android.os.Handler
import com.nycdesk.app.net.FileTransport
import com.nycdesk.app.protocol.FileOpsMsg
import com.nycdesk.app.files.fmDescribeRemoteError

/**
 * Android 控制端的远端文件操作桥。一个会话同时只允许一个元数据操作等待应答，
 * 避免协议没有 request id 时把两个同类型回复交给错误的按钮。
 */
class FmRemoteOperations(
    private val transport: FileTransport,
    private val main: Handler,
    private val timeoutMs: Long = 15_000L,
) {
    private enum class Kind { MKDIR, DELETE, MOVE, RENAME }

    private data class Pending(
        val kind: Kind,
        val label: String,
        val expectedPaths: Set<String>,
        val callback: (String?) -> Unit,
        val timeout: Runnable,
    )

    private val lock = Any()
    private var pending: Pending? = null

    fun makeDirectory(path: String, callback: (String?) -> Unit) =
        request(Kind.MKDIR, "新建文件夹", setOf(path), FileOpsMsg.mkdirRequest(path, parents = false), callback)

    fun delete(path: String, recursive: Boolean, callback: (String?) -> Unit) =
        request(Kind.DELETE, "删除", setOf(path), FileOpsMsg.deleteRequest(path, recursive), callback)

    fun move(from: String, to: String, callback: (String?) -> Unit) =
        request(Kind.MOVE, "移动", setOf(from, to), FileOpsMsg.moveRequest(from, to), callback)

    fun rename(path: String, name: String, callback: (String?) -> Unit) =
        request(Kind.RENAME, "重命名", setOf(path), FileOpsMsg.renameRequest(path, name), callback)

    fun onMessage(message: FileOpsMsg.Inbound) {
        val pair = when (message) {
            is FileOpsMsg.Inbound.Mkdir -> Kind.MKDIR to message.reply
            is FileOpsMsg.Inbound.Delete -> Kind.DELETE to message.reply
            is FileOpsMsg.Inbound.Move -> Kind.MOVE to message.reply
            is FileOpsMsg.Inbound.Rename -> Kind.RENAME to message.reply
            else -> null
        } ?: return

        val finished = synchronized(lock) {
            val current = pending ?: return
            if (current.kind != pair.first) return
            if (pair.second.path.isNotEmpty() && pair.second.path !in current.expectedPaths) return
            pending = null
            main.removeCallbacks(current.timeout)
            current
        }
        val reply = pair.second
        val error = if (reply.ok) {
            null
        } else if (reply.errorCode.isEmpty()) {
            reply.message.ifEmpty { "被控端操作失败，但没有返回错误原因" }
        } else {
            fmDescribeRemoteError(reply.errorCode, reply.message)
        }
        main.post { finished.callback(error) }
    }

    fun cancel(reason: String = "会话已结束") {
        val current = synchronized(lock) { pending.also { pending = null } } ?: return
        main.removeCallbacks(current.timeout)
        main.post { current.callback(reason) }
    }

    private fun request(
        kind: Kind,
        label: String,
        expectedPaths: Set<String>,
        wireMessage: String,
        callback: (String?) -> Unit,
    ) {
        val timeout = Runnable { failIfPending(kind, "被控端${label}超时：没有收到应答，请刷新后确认结果") }
        val created = Pending(kind, label, expectedPaths, callback, timeout)
        val accepted = synchronized(lock) {
            if (pending != null) {
                false
            } else {
                pending = created
                true
            }
        }
        if (!accepted) {
            main.post { callback("另一项远端文件操作尚未完成，请稍后再试") }
            return
        }

        main.postDelayed(timeout, timeoutMs)
        if (!transport.sendControl(wireMessage)) {
            failIfPending(kind, "无法发送${label}请求：会话写通道不可用")
        }
    }

    private fun failIfPending(kind: Kind, reason: String) {
        val current = synchronized(lock) {
            val found = pending
            if (found?.kind != kind) return
            pending = null
            found
        }
        main.removeCallbacks(current.timeout)
        current.callback(reason)
    }
}
