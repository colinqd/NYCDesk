package com.nycdesk.app.net

import android.os.Handler
import com.nycdesk.app.files.fmDescribeRemoteError
import com.nycdesk.app.protocol.FileOpsMsg

/**
 * Android 控制端的远端文件操作桥。一个会话同时只允许一个元数据操作等待应答。
 *
 * 协议没有请求 id，所以「这条应答属于哪一次请求」在超时/重连之后无法从线上区分：
 * 迟到的旧应答与本次请求的 kind + path 完全一样。两道闸把不可区分变成可区分：
 *
 *   * 世代号：超时与会话结束都让世代号 +1。旧世代的操作留在 [FmRemoteOperationPairing] 的
 *     `abandoned` 槽里，它的迟到应答只许丢弃，同目标的重试在复核窗口结束前一律拒绝
 *     —— 不许拿一条旧帧冒充新请求的结果。
 *   * file_stat 复核：写操作回报 `ok` 只是「宿主认为自己做了」，展示前用 file_stat 看结果。
 *     一句错配的「已完成」比一句「没确认」贵得多：用户会据此相信文件已经在目标位置。
 *
 * 两道闸都在 [FmRemoteOperationPairing] 里；本类只负责把四种操作翻译成请求。
 */
class FmRemoteOperations(
    private val transport: FileTransport,
    private val main: Handler,
    timeoutMs: Long = 15_000L,
) {
    private val pairing = FmRemoteOperationPairing(transport, main, timeoutMs)

    fun makeDirectory(path: String, callback: (String?) -> Unit) =
        pairing.begin(
            FmRemoteOpKind.MKDIR,
            "新建文件夹",
            listOf(path),
            FileOpsMsg.mkdirRequest(path, parents = false),
            callback,
        )

    fun delete(path: String, recursive: Boolean, callback: (String?) -> Unit) =
        pairing.begin(
            FmRemoteOpKind.DELETE,
            "删除",
            listOf(path),
            FileOpsMsg.deleteRequest(path, recursive),
            callback,
        )

    fun move(from: String, to: String, callback: (String?) -> Unit) =
        pairing.begin(
            FmRemoteOpKind.MOVE,
            "移动",
            listOf(from, to),
            FileOpsMsg.moveRequest(from, to),
            callback,
        )

    fun rename(path: String, name: String, callback: (String?) -> Unit) =
        pairing.begin(
            FmRemoteOpKind.RENAME,
            "重命名",
            listOf(path),
            FileOpsMsg.renameRequest(path, name),
            callback,
        )

    fun onMessage(message: FileOpsMsg.Inbound) = pairing.onMessage(message)

    fun cancel(reason: String = "会话已结束") = pairing.cancel(reason)

    /** 被丢弃的旧世代应答条数：它涨说明线上真有错配应答，排障时先看这个数。 */
    val staleReplyDrops: Long get() = pairing.staleReplyDrops
}

internal enum class FmRemoteOpKind { MKDIR, DELETE, MOVE, RENAME }

/** 复核时对一条路径的期望；`mustExist=false` 表示「操作完成后它必须已经不在」。 */
private class FmExpect(val path: String, val mustExist: Boolean, val mustBeDir: Boolean = false)

/** 一次在途操作：请求目标、它属于哪个世代、以及走到哪一步（等应答 / 等复核）。 */
private class FmPending(
    val kind: FmRemoteOpKind,
    val label: String,
    val targets: List<String>,
    val epoch: Long,
    val callback: (String?) -> Unit,
) {
    var reply: FileOpsMsg.OpReply? = null
    var expects: List<FmExpect> = emptyList()
    var confirmPaths: List<String> = emptyList()
    var timeout: Runnable? = null

    /**
     * 这条应答是不是在说本次请求。move 的应答不带 `path`（schema 只有 from/to），
     * 所以它必须按 from + to 两个值配对；其余三种回显 path。
     */
    fun accepts(kind: FmRemoteOpKind, reply: FileOpsMsg.OpReply, from: String, to: String): Boolean {
        if (this.kind != kind) return false
        return when (kind) {
            FmRemoteOpKind.MOVE -> targets == listOf(from, to)
            else -> reply.path.isNotEmpty() && reply.path in targets
        }
    }
}

/** 写操作结果的复核语义：请求目标 → 它成功之后应该是什么样。 */
private object FmOpVerification {
    fun expects(kind: FmRemoteOpKind, targets: List<String>): List<FmExpect> = when (kind) {
        FmRemoteOpKind.MKDIR -> listOf(FmExpect(targets.single(), mustExist = true, mustBeDir = true))
        FmRemoteOpKind.DELETE -> listOf(FmExpect(targets.single(), mustExist = false))
        FmRemoteOpKind.MOVE -> moveExpects(targets.first(), targets.last())
        FmRemoteOpKind.RENAME -> listOf(FmExpect(targets.single(), mustExist = false))
    }

    /** 改名只有等应答才知道新路径：`new_path` 是 schema 里给复核用的那一个字段。 */
    fun renameExpects(reply: FileOpsMsg.OpReply, source: String): List<FmExpect> {
        val target = reply.newPath
        if (target.isEmpty() || target == source) return listOf(FmExpect(source, mustExist = false))
        return moveExpects(source, target)
    }

    // 两端只差大小写时（Windows 上的纯大小写改名/移动）不能同时要求「源消失 + 目标存在」：
    // 大小写不敏感的宿主用源路径 stat 命中的就是改名后的那个条目，exists=true 会被读成
    // 「源还在、改名没发生」。这种路径对只要求目标存在 —— 它才是用户眼里的结果。
    private fun moveExpects(from: String, to: String): List<FmExpect> =
        if (from.equals(to, ignoreCase = true)) {
            listOf(FmExpect(to, mustExist = true))
        } else {
            listOf(FmExpect(from, mustExist = false), FmExpect(to, mustExist = true))
        }

    fun describeFailure(reply: FileOpsMsg.OpReply): String = if (reply.errorCode.isEmpty()) {
        reply.message.ifEmpty { "被控端操作失败，但没有返回错误原因" }
    } else {
        fmDescribeRemoteError(reply.errorCode, reply.message)
    }

    fun verify(pending: FmPending, stats: Map<String, FileOpsMsg.StatEntry>): String? {
        for (expect in pending.expects) {
            val entry = stats[expect.path]
            if (entry == null) {
                return "被控端回报成功，但复核没有返回「${expect.path}」的状态"
            }
            // 只有 FILE_NOT_FOUND 能读成「不存在」。native OnStat 对查属性失败的路径写
            // exists=false + 真实错误码（权限/占用），把它当成功等于把「查不到」卖成「删掉了」。
            if (!entry.exists && entry.errorCode.isNotEmpty() &&
                entry.errorCode != FileOpsMsg.ERR_NOT_FOUND
            ) {
                return "复核查不到「${expect.path}」的状态（${entry.errorCode}）"
            }
            if (expect.mustExist && !entry.exists) {
                return "被控端回报成功，但复核发现「${expect.path}」不存在"
            }
            if (expect.mustExist && expect.mustBeDir && !entry.isDir) {
                return "被控端回报成功，但复核发现「${expect.path}」不是目录"
            }
            if (!expect.mustExist && entry.exists) {
                return "被控端回报成功，但复核发现「${expect.path}」仍然存在"
            }
        }
        return null
    }
}

private class FmRemoteOperationPairing(
    private val transport: FileTransport,
    private val main: Handler,
    private val timeoutMs: Long,
) {
    private val lock = Any()
    private var epoch = 0L
    private var pending: FmPending? = null

    /** 超时后仍在上一世代的请求：留着只为识别并丢弃它的迟到应答，不是「还在等」。 */
    private var abandoned: FmPending? = null

    var staleReplyDrops = 0L
        private set

    fun begin(
        kind: FmRemoteOpKind,
        label: String,
        targets: List<String>,
        wire: String,
        callback: (String?) -> Unit,
    ) {
        var rejection: String? = null
        var created: FmPending? = null
        synchronized(lock) {
            val active = pending
            val stale = abandoned
            when {
                active != null -> rejection = "另一项远端文件操作尚未完成，请稍后再试"
                // 不看 kind：上一世代留下的 file_stat 应答按「路径覆盖」就能冒充本次复核，
                // 与它当初是哪种写操作无关（DELETE 超时后改 MKDIR 同一目标也会撞）。
                stale != null && stale.targets.any { it in targets } ->
                    rejection = "上一次${stale.label}超时，正在确认结果，请稍候再试"
                else -> {
                    val fresh = FmPending(kind, label, targets, epoch, callback)
                    fresh.expects = FmOpVerification.expects(kind, targets)
                    pending = fresh
                    created = fresh
                }
            }
        }
        val current = created
        if (current == null) {
            main.post { callback(rejection.orEmpty()) }
            return
        }
        val timeout = Runnable { timeout(current) }
        current.timeout = timeout
        main.postDelayed(timeout, timeoutMs)
        if (!transport.sendControl(wire)) {
            settle(current, "无法发送${label}请求：会话写通道不可用")
        }
    }

    fun onMessage(message: FileOpsMsg.Inbound) {
        when (message) {
            is FileOpsMsg.Inbound.Stat -> onStat(message.reply)
            is FileOpsMsg.Inbound.Mkdir -> onReply(message.reply, FmRemoteOpKind.MKDIR, "", "")
            is FileOpsMsg.Inbound.Delete -> onReply(message.reply, FmRemoteOpKind.DELETE, "", "")
            is FileOpsMsg.Inbound.Move ->
                onReply(message.reply, FmRemoteOpKind.MOVE, message.from, message.to)
            is FileOpsMsg.Inbound.Rename -> onReply(message.reply, FmRemoteOpKind.RENAME, "", "")
            else -> Unit
        }
    }

    fun cancel(reason: String) {
        val current = synchronized(lock) {
            val found = pending
            pending = null
            abandoned = null
            epoch += 1
            found
        } ?: return
        current.timeout?.let(main::removeCallbacks)
        main.post { current.callback(reason) }
    }

    private fun onReply(
        reply: FileOpsMsg.OpReply,
        kind: FmRemoteOpKind,
        from: String,
        to: String,
    ) {
        val current = synchronized(lock) {
            val found = pending
            val stale = abandoned
            when {
                found == null && stale != null &&
                    stale.accepts(kind, reply, from, to) -> {
                    staleReplyDrops += 1
                    null
                }
                found == null -> null
                found.epoch != epoch || found.reply != null -> null
                !found.accepts(kind, reply, from, to) -> null
                else -> found
            }
        } ?: return

        if (!reply.ok) {
            settle(current, FmOpVerification.describeFailure(reply))
            return
        }
        current.reply = reply
        if (current.kind == FmRemoteOpKind.RENAME) {
            current.expects = FmOpVerification.renameExpects(reply, current.targets.single())
        }
        current.confirmPaths = current.expects.map { it.path }
        // 复核也是一种等待：把同一个超时从「等应答」挪到「等复核」。
        current.timeout?.let(main::removeCallbacks)
        current.timeout?.let { main.postDelayed(it, timeoutMs) }
        if (!transport.sendControl(FileOpsMsg.statRequest(current.confirmPaths))) {
            settle(current, "被控端${current.label}回报成功，但复核请求发不出去：无法确认结果")
        }
    }

    private fun onStat(reply: FileOpsMsg.StatReply) {
        val stats = reply.stats.associateBy { it.path }
        // 复核应答也可能同时是上一世代窗口的终点，所以这里不能提前 return：
        // 待复核的操作与 abandoned 是两件事，一条 stat 可以同时结束它们。
        // 不在这里清 pending：由 settle 按「是否仍持有」决定唯一一次回调。
        val current = synchronized(lock) {
            val found = pending
            if (isConfirmReply(found, stats)) found else null
        }
        if (current != null) settle(current, statVerdict(current, reply, stats))
        synchronized(lock) {
            val stale = abandoned
            if (stale != null) {
                val watched = if (stale.confirmPaths.isEmpty()) stale.targets else stale.confirmPaths
                if (stats.keys.containsAll(watched)) abandoned = null
            }
        }
    }

    private fun isConfirmReply(
        found: FmPending?,
        stats: Map<String, FileOpsMsg.StatEntry>,
    ): Boolean {
        if (found == null) return false
        if (found.reply == null || found.confirmPaths.isEmpty()) return false
        return stats.keys.containsAll(found.confirmPaths)
    }

    private fun statVerdict(
        current: FmPending,
        reply: FileOpsMsg.StatReply,
        stats: Map<String, FileOpsMsg.StatEntry>,
    ): String? = if (reply.ok) {
        FmOpVerification.verify(current, stats)
    } else {
        "被控端${current.label}回报成功，但复核请求失败：" +
            reply.message.ifEmpty { reply.errorCode.ifEmpty { "被控端未给出原因" } }
    }

    private fun timeout(current: FmPending) {
        synchronized(lock) {
            if (pending !== current) return
            pending = null
            abandoned = current
            epoch += 1
        }
        val unconfirmed = current.reply == null
        val reason = if (unconfirmed) {
            "被控端${current.label}超时：没有收到应答，请刷新后确认结果"
        } else {
            "被控端${current.label}已回报成功，但复核结果没有回来：请刷新后确认"
        }
        // 没收到应答时才需要再查一次：这是「到底成没成」唯一的事实来源，
        // 也是旧世代窗口的终点。发不出去就只能等窗口自然过期，别把「查不了」说成「已生效」。
        if (unconfirmed) {
            transport.sendControl(FileOpsMsg.statRequest(current.targets))
        }
        main.postDelayed(Runnable { clearAbandoned(current) }, timeoutMs)
        main.post { current.callback(reason) }
    }

    private fun clearAbandoned(current: FmPending) {
        synchronized(lock) {
            if (abandoned === current) abandoned = null
        }
    }

    private fun settle(current: FmPending, error: String?) {
        // 只有「现在仍持有这次操作」的那条路径能交付结果。cancel/timeout 与应答在不同线程
        // 上相撞时，两个调用都可能走到这里：抢到 pending 的只许一个，另一个静默退出，
        // 否则同一个操作的按钮回调会被叫两次（界面会弹两次 toast、或刷新两次）。
        val owned = synchronized(lock) {
            if (pending === current) {
                pending = null
                true
            } else {
                false
            }
        }
        if (!owned) return
        current.timeout?.let(main::removeCallbacks)
        main.post { current.callback(error) }
    }
}
