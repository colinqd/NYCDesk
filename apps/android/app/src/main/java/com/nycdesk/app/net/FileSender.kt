package com.nycdesk.app.net

import com.nycdesk.app.protocol.FileInbound
import com.nycdesk.app.protocol.FileMsg
import com.nycdesk.app.protocol.FileRejectReason
import java.io.Closeable
import java.io.IOException
import java.util.UUID

/**
 * 文件发送端的出站口。
 *
 * 为什么不是一个 `send(String)`：文件块与输入帧的**优先级不同**，而优先级只能由发送口
 * 决定（它是唯一知道队列里有什么的一方）。把「这条要保序不能丢」「这条可以等」写进接口，
 * 发送端就不可能把一块 64 KB 当普通控制帧塞进去。
 */
interface FileTransport {
    /** 可靠通道（offer / reject / cancel）：丢了就没有第二次，失败返回 false。 */
    fun sendControl(json: String): Boolean

    /** 大宗通道（chunk / done）：队列满返回 false，调用方下一拍重试，**绝不阻塞**。 */
    fun sendBulk(json: String): Boolean

    /** 有没有输入帧在排队。为 true 时文件块必须让路（输入晚了就是用户手指迟滞）。 */
    fun inputPending(): Boolean

    /** 发送口对链路速率的估计（字节/秒）；0 = 还不知道。 */
    fun linkBytesPerSecond(): Long
}

/** 源文件：随机位置读，供断点续传从对端认可的起点开始读。 */
interface FileSource {
    val name: String
    val size: Long

    /** 从 [offset] 读至多 [want] 字节；读不满（文件在传输中被截短）由调用方判失败，不补零。 */
    @Throws(IOException::class)
    fun read(offset: Long, want: Int): ByteArray

    fun close()
}

/** 一次发送的结局原因。每一种都必须单独可读 —— 合成一句「失败」就没人知道下一步做什么。 */
sealed class FileSendFailure {
    /** 对端明确拒绝，[reason] 是它给的原因（五种原因对应五种动作，见 FileTransferText）。 */
    data class Rejected(val reason: FileRejectReason) : FileSendFailure()

    /** 对端中止（file_cancel）。原因只用于展示，协议明文规定不做机器分支。 */
    data class PeerCancelled(val reason: String) : FileSendFailure()

    /** 本机用户取消。 */
    data object LocalCancelled : FileSendFailure()

    /** 源文件读不出来（被移动/删除/权限变化/读不满）：如实失败，绝不补零。 */
    data class SourceBroken(val detail: String) : FileSendFailure()

    /**
     * 对端要求的续传起点**超过**了本端已发字节：中间必然有一段它没收到，
     * 继续发只会写出一份错位的文件，所以当场停下。
     */
    data class PeerResumeAhead(val resumeFrom: Long, val sent: Long) : FileSendFailure()

    /** file_done 已发出，但等不到对端「校验并落盘」的确认。 */
    data object VerifyTimeout : FileSendFailure()

    /** 会话通道已经不在（写不出去）。 */
    data object ChannelClosed : FileSendFailure()
}

/**
 * 发送端状态机（schema_rev 21 的 file_offer/accept/reject/chunk/done/cancel）。
 *
 * 状态：`Idle → Offering → Sending → Done / Failed / Cancelled`；终态可以被下一次
 * [offer] 重新武装（同一连接要连发多份文件）。`file_done` 之后的
 * 「等对端校验」仍算 Sending（[awaitingVerify]），因为**成功只有一个判据**：对端回一条
 * `window_bytes = 0` 且 `resume_from >= size` 的 file_accept（接收端校验通过并原子改名
 * 之后才发）。把「我发完了」当成「传成功了」，正是 COL-98 那一类「失败显示成成功」。
 *
 * 时间片化（本类的第二条硬约束）：[pump] 每轮最多发 [MAX_BYTES_PER_PUMP] 字节 /
 * [MAX_CHUNKS_PER_PUMP] 块就返回，并在每块之前检查 [FileTransport.inputPending] ——
 * 有输入排队就立刻让路。这保证了「一次 pump 的占用时间有上界」，而会话循环在两次
 * pump 之间照常处理入站帧；视频与输入不会被一份 100 MB 的文件饿死。
 */
class FileSender(
    private val transport: FileTransport,
    private val clock: () -> Long = { System.nanoTime() / 1_000_000L },
    private val newTransferId: () -> String = { UUID.randomUUID().toString() },
    private val verifyTimeoutMs: Long = VERIFY_TIMEOUT_MS,
) {
    enum class State { Idle, Offering, Sending, Done, Failed, Cancelled }

    var state: State = State.Idle
        private set

    var transferId: String = ""
        private set

    /** 源文件与它的整文件 SHA-256；两者都在 [offer] 那一刻固定下来。 */
    private var source: FileSource? = null
    var name: String = ""
        private set
    var totalBytes: Long = 0
        private set
    var sha256: ByteArray = ByteArray(0)
        private set

    /** 已交给发送口的字节数（= 下一次要读的偏移）。 */
    var sentBytes: Long = 0
        private set
    var chunkCount: Long = 0
        private set

    /** 窗口耗尽的次数：与 [creditRounds] 对照读，回答「是 RTT 受限还是带宽受限」。 */
    var windowWaits: Long = 0
        private set
    var creditRounds: Long = 0
        private set

    /** file_done 已发、等对端校验确认。 */
    var awaitingVerify: Boolean = false
        private set

    var failure: FileSendFailure? = null
        private set

    private var nextOffset: Long = 0
    private var creditFrom: Long = 0
    private var creditWindow: Long = 0
    private var verifyDeadlineMs: Long = 0
    private var finishing = false

    val active: Boolean
        get() = state == State.Offering || state == State.Sending

    /**
     * 打开一次传输：发 file_offer，进入 Offering。
     *
     * [sha256] 由调用方算（读整份文件是 I/O，不该在状态机里同步做，更不能在主线程）；
     * 这里只负责把它原样放进 offer，并在 [pump] 的 file_done 里再给一次。
     */
    fun offer(source: FileSource, sha256: ByteArray, targetDir: String = ""): Boolean {
        // 终态（Done/Failed/Cancelled）可以重新出发：控制器按连接复用本实例，否则同一会话
        // 第二份文件会被这一行静默拒掉（failure 仍是 null，调用方连一行记录都生不出来）。
        if (active) return false
        finishing = false
        this.source = source
        this.sha256 = sha256
        name = source.name
        totalBytes = source.size
        nextOffset = 0
        sentBytes = 0
        creditFrom = 0
        creditWindow = 0
        awaitingVerify = false
        failure = null
        transferId = newTransferId()
        val body = FileMsg.offer(
            transferId = transferId,
            name = name,
            size = totalBytes,
            sha256 = sha256,
            targetDir = targetDir,
        )
        if (!transport.sendControl(body)) {
            fail(FileSendFailure.ChannelClosed)
            return false
        }
        state = State.Offering
        return true
    }

    /**
     * 对端同意（也用作后续信用更新）。
     *
     * Offering 阶段的 `resume_from > 0` 是**合法的前移**（对端 .part 里已经有这一段）；
     * 一旦进入 Sending 再往前跳就意味着中间有缺口，继续只会写出错位的文件。
     */
    fun onAccept(accept: FileInbound.Accept) {
        if (accept.transferId != transferId || transferId.isEmpty()) return
        creditRounds++
        if (awaitingVerify) {
            if (accept.windowBytes == 0L && accept.resumeFrom >= totalBytes) finish(true)
            return
        }
        if (state != State.Offering && state != State.Sending) return
        if (accept.resumeFrom > totalBytes) {
            failWithCancel(FileSendFailure.PeerResumeAhead(accept.resumeFrom, nextOffset))
            return
        }
        if (state == State.Sending && accept.resumeFrom > nextOffset) {
            failWithCancel(FileSendFailure.PeerResumeAhead(accept.resumeFrom, nextOffset))
            return
        }
        if (state == State.Offering) {
            nextOffset = accept.resumeFrom
            sentBytes = nextOffset
        }
        creditFrom = accept.resumeFrom
        creditWindow = accept.windowBytes
        state = State.Sending
    }

    fun onReject(reject: FileInbound.Reject) {
        if (reject.transferId != transferId || transferId.isEmpty()) return
        fail(FileSendFailure.Rejected(reject.reason))
    }

    fun onCancel(cancel: FileInbound.Cancel) {
        if (cancel.transferId != transferId || transferId.isEmpty()) return
        if (!active && !awaitingVerify) return
        fail(FileSendFailure.PeerCancelled(cancel.reason))
        state = State.Cancelled
    }

    /** 本机取消：先发 file_cancel（对端据此删掉 .part），再关文件。 */
    fun cancel(reason: String = "cancelled") {
        if (!active && !awaitingVerify) return
        transport.sendControl(FileMsg.cancel(transferId, reason.ifBlank { "cancelled" }))
        fail(FileSendFailure.LocalCancelled)
        state = State.Cancelled
    }

    /** 对端消息入口（SessionClient 的入站回调转过来）。 */
    fun onInbound(message: FileInbound) {
        when (message) {
            is FileInbound.Accept -> onAccept(message)
            is FileInbound.Reject -> onReject(message)
            is FileInbound.Cancel -> onCancel(message)
            is FileInbound.Offer, is FileInbound.Chunk, is FileInbound.Done -> Unit
        }
    }

    /**
     * 发一轮：至多 [MAX_CHUNKS_PER_PUMP] 块 / [MAX_BYTES_PER_PUMP] 字节，遇输入排队立刻让路。
     *
     * @return true = 这一拍真的往前走了（偏移前进或状态发生迁移）。
     */
    fun pump(): Boolean {
        if (awaitingVerify) {
            if (clock() >= verifyDeadlineMs) fail(FileSendFailure.VerifyTimeout)
            return false
        }
        if (state != State.Sending) return false
        val startOffset = nextOffset
        var bytesThisPump = 0L
        var chunksThisPump = 0
        while (chunksThisPump < MAX_CHUNKS_PER_PUMP && bytesThisPump < MAX_BYTES_PER_PUMP) {
            if (nextOffset >= totalBytes) {
                if (!sendDone()) return nextOffset != startOffset
                return true
            }
            // 输入优先：每块之前问一次，而不是每轮问一次 —— 一块在慢链路上几百毫秒，
            // 「轮」的粒度会让输入最多等一整轮。
            if (transport.inputPending()) return nextOffset != startOffset
            val available = creditFrom + creditWindow - nextOffset
            if (available <= 0L) {
                windowWaits++
                return nextOffset != startOffset
            }
            val want = minOf(
                totalBytes - nextOffset,
                available,
                chunkBytes().toLong(),
                MAX_BYTES_PER_PUMP - bytesThisPump,
            ).toInt()
            val emitted = sendChunk(want)
            if (emitted == 0) return nextOffset != startOffset
            bytesThisPump += emitted
            chunksThisPump++
        }
        return nextOffset != startOffset
    }

    /**
     * 这一块切多大：按发送口的速率估计折成 [CHUNK_BUDGET_MS] 的字节数，clamp 到
     * [MIN_CHUNK_BYTES]..[FileMsg.CHUNK_BYTES]。速率未知时从最小块起步 —— 上限起步的代价
     * 在慢链路上实测过：一个 64 KB 块要占住发送口几秒，输入在这段时间里完全出不去。
     */
    private fun chunkBytes(): Int {
        val rate = transport.linkBytesPerSecond()
        if (rate <= 0L) return MIN_CHUNK_BYTES
        val byBudget = rate * CHUNK_BUDGET_MS / 1000L
        return byBudget.coerceIn(MIN_CHUNK_BYTES.toLong(), FileMsg.CHUNK_BYTES.toLong()).toInt()
    }

    /** 读一块、编码、交给大宗通道；返回真正入队的字节数（0 = 发送口满，下一拍重读同一块）。 */
    private fun sendChunk(want: Int): Int {
        val src = source ?: run {
            failWithCancel(FileSendFailure.SourceBroken("源文件已关闭"))
            return 0
        }
        val data = try {
            src.read(nextOffset, want)
        } catch (e: IOException) {
            failWithCancel(FileSendFailure.SourceBroken(e.message ?: e.javaClass.simpleName))
            return 0
        }
        if (data.isEmpty()) {
            // 读不到字节而偏移还没到末尾 = 文件在传输中被截短。补零会把一份坏文件送成"成功"。
            failWithCancel(FileSendFailure.SourceBroken("读取返回 0 字节 @$nextOffset"))
            return 0
        }
        val body = FileMsg.chunk(transferId, nextOffset, data)
        if (!transport.sendBulk(body)) return 0
        nextOffset += data.size
        sentBytes = nextOffset
        chunkCount++
        return data.size
    }

    private fun sendDone(): Boolean {
        if (!transport.sendBulk(FileMsg.done(transferId, totalBytes, sha256, ok = true))) return false
        awaitingVerify = true
        verifyDeadlineMs = clock() + verifyTimeoutMs
        return true
    }

    private fun failWithCancel(reason: FileSendFailure) {
        transport.sendControl(FileMsg.cancel(transferId, cancelTextFor(reason)))
        fail(reason)
    }

    private fun cancelTextFor(reason: FileSendFailure): String = when (reason) {
        is FileSendFailure.PeerResumeAhead -> "peer resume_from ${reason.resumeFrom} beyond sent ${reason.sent}"
        is FileSendFailure.SourceBroken -> "source error: ${reason.detail}"
        else -> "aborted"
    }

    private fun fail(reason: FileSendFailure) {
        if (finishing) return
        finishing = true
        failure = reason
        awaitingVerify = false
        state = State.Failed
        source?.let {
            try {
                it.close()
            } catch (_: Exception) {
            }
        }
        source = null
    }

    private fun finish(ok: Boolean) {
        if (finishing) return
        finishing = true
        awaitingVerify = false
        state = if (ok) State.Done else State.Failed
        source?.let {
            try {
                it.close()
            } catch (_: Exception) {
            }
        }
        source = null
    }

    companion object {
        /** 单轮最多发多少块：512 KB 一轮，之后必须让会话循环喘一口气。 */
        const val MAX_CHUNKS_PER_PUMP: Int = 8
        const val MAX_BYTES_PER_PUMP: Long = 512L * 1024L
        const val MIN_CHUNK_BYTES: Int = 1024
        const val CHUNK_BUDGET_MS: Long = 50L

        /**
         * 等对端「校验并落盘」的上限。大文件在慢盘上算整文件 SHA-256 要几十秒；
         * 超时即判失败 —— 用户看到「失败」而不是一个还不知道结果的绿勾。
         */
        const val VERIFY_TIMEOUT_MS: Long = 60_000L
    }
}

/** 生产实现：把文件族的消息接进 SessionClient 的分类写队列。 */
class SessionFileTransport(private val client: SessionClient) : FileTransport {
    override fun sendControl(json: String): Boolean = try {
        client.sendFileControl(json)
        true
    } catch (_: IOException) {
        false
    }

    override fun sendBulk(json: String): Boolean = client.queueFileFrame(json)

    override fun inputPending(): Boolean = client.inputFramesPending

    override fun linkBytesPerSecond(): Long = client.linkBytesPerSecond
}

/** 让 [FileSource] 与 [Closeable] 同寿：传输结束一律关文件，不留句柄给下一次。 */
internal fun FileSource.closeQuietly() {
    try {
        close()
    } catch (_: Exception) {
    }
}
