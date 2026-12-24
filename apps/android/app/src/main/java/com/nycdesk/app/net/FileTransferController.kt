package com.nycdesk.app.net

import com.nycdesk.app.protocol.FileBrowseMsg
import com.nycdesk.app.protocol.FileChannelMsg
import com.nycdesk.app.protocol.FileInbound
import com.nycdesk.app.protocol.FileMsg
import com.nycdesk.app.protocol.FileRejectReason
import java.io.File
import java.io.IOException
import java.security.MessageDigest

/** 传输在界面上处于哪一段。与 [FileSender.State] 分开是因为「正在算校验值」不属于协议状态。 */
enum class TransferStage { HASHING, OFFERING, SENDING, VERIFYING, DONE, FAILED, CANCELLED }

/**
 * 界面上的一行传输。**不可变**：进度更新一律换一个新对象，UI 不会读到半个状态。
 *
 * [stage] 是唯一的成功判据来源：没有一条路径能在没有对端确认的情况下把它写成 [DONE]。
 */
data class TransferRow(
    val id: String,
    val name: String,
    val totalBytes: Long,
    val sentBytes: Long,
    val stage: TransferStage,
    val detail: String = "",
    val rateBytesPerSecond: Long = 0,
    val etaMs: Long = 0,
    /** true = 下载（电脑 → 手机），false = 上传。[stage] 的语义两边相同。 */
    val inbound: Boolean = false,
    /**
     * 对端确认这条任务处于暂停态（`file_task_status.state == paused`）。
     *
     * 为什么不在本端自己记：暂停是**发送端**的动作，接收端只是被通知。本端记一份就会
     * 出现"我点了暂停、界面变了、对端还在发"—— 而用户看到的进度条会继续涨。
     */
    val paused: Boolean = false,
    /** 失败且可以重试（有源文件、不是被对端拒绝）。 */
    val retryable: Boolean = false,
) {
    val active: Boolean
        get() = stage == TransferStage.HASHING || stage == TransferStage.OFFERING ||
            stage == TransferStage.SENDING || stage == TransferStage.VERIFYING
}

/** 对端发来的接收要约（file_offer，方向 host_to_client）。 */
data class IncomingOffer(
    val id: String,
    val name: String,
    val size: Long,
    val sha256: ByteArray,
    val resumeFrom: Long,
) {
    override fun equals(other: Any?): Boolean = this === other ||
        (other is IncomingOffer && other.id == id && other.name == name && other.size == size &&
            other.sha256.contentEquals(sha256) && other.resumeFrom == resumeFrom)

    override fun hashCode(): Int = id.hashCode()
}

/** 面板一屏需要的东西。控制器每次变化推一份，UI 只负责画。 */
data class FileTransferSnapshot(
    val rows: List<TransferRow> = emptyList(),
    val offers: List<IncomingOffer> = emptyList(),
) {
    val activeCount: Int get() = rows.count { it.active }
}

/**
 * 发送侧控制器：把 [FileSender] 挂到一条自己的线程上按时拍推进，并把状态换成界面行。
 *
 * 为什么单独一条线程：`pump()` 里要做「读盘 + base64 + JSON 编码」，那是纯 CPU/IO，
 * 放进会话读线程会推迟入站帧处理，放进 UI 线程就是 NYCD-100 那类
 * `NetworkOnMainThreadException`。这条线程只碰**出站**（写队列），socket 仍然只有
 * SessionClient 的写线程碰。
 *
 * 线程纪律：所有对 [FileSender] 的访问都在 [lock] 里；[onChanged] 在锁外调用，
 * 且来自这条线程或会话读线程 —— 实现方（UI）必须自己 post 回主线程。
 */
class FileTransferController(
    private val transport: FileTransport,
    private val hasher: (FileSource) -> ByteArray = ::sha256Of,
    private val clock: () -> Long = { System.nanoTime() / 1_000_000L },
    private val onChanged: (FileTransferSnapshot) -> Unit = {},
    private val maxHistory: Int = 6,
    /** 下载落盘目录（应用的专属外部目录）。null = 这台设备拿不到，下载会如实失败。 */
    private val downloads: File? = null,
) {
    private val lock = Any()
    private val sender = FileSender(transport, clock)
    private val receiver = FileReceiver(transport)
    private val history = ArrayDeque<TransferRow>()

    private var pendingSource: FileSource? = null
    private var pendingName: String = ""
    /** 上传落点（schema_rev 30 的 target_dir）：空 = 被控端的接收目录。 */
    private var pendingTargetDir: String = ""
    private var hashing = false
    private var currentName = ""
    private var currentTotal = 0L
    private var rateBytesPerSecond = 0L

    /**
     * 已经收过尾的那一条 transfer。收尾的幂等判据必须是它，**不能**是「历史里还有没有这一行」：
     * 行会被 [maxHistory] 挤出去，挤出之后再按「不在历史里」判断就会把旧行重新 `addFirst`，
     * 面板上那条早就完成的传输会突然跳回最前面，看起来比之后完成的都新。
     */
    private var retiredTransferId = ""

    private var lastSampleMs = 0L
    private var lastSampleBytes = 0L
    private var lastPublishMs = 0L
    private var lastPublishKey = ""

    @Volatile
    private var stopped = true
    private var worker: Thread? = null

    /**
     * 叫醒推进线程用的监视器（**不用 Thread.interrupt**）。
     *
     * 为什么：推进线程会在 `ContentFileSource.read` 里做 `FileChannel.read`，而 NIO 的
     * 可中断通道一旦被 interrupt 就会抛 `ClosedByInterruptException` **并关闭 fd** ——
     * 真机上表现为传到大半突然 SourceBroken（NYCD-360 在 ~4.5MB 处复现）。
     * 用 wait/notify 叫醒只打断空闲等待，不碰正在读盘的线程。
     */
    private val wakeLock = Object()
    private var wakeRequested = false

    private val offers = mutableListOf<IncomingOffer>()

    /** 已发出 file_get、还没等到那条 file_offer 的下载目标（把 offer 认领成"我点的那份"）。 */
    private var pendingDownload: String? = null
    /** 本端刚发过暂停的那条任务（对端确认之前界面先按"暂停中"显示）。 */
    private var pausedTransferId: String = ""
    /** 对端报的速率与暂停态（只有独立文件通道会填）。 */
    private var peerRateBps: Long = 0
    private var peerPaused: Boolean = false
    /** 上一次发送的重试工厂与目标目录（失败后 retry 用）。 */
    private var lastRetryFactory: (() -> FileSource)? = null
    private var lastTargetDir: String = ""

    /** 启动推进线程（一次一个连接一个控制器，与 SessionClient 同寿）。 */
    fun start() {
        if (worker != null) return
        stopped = false
        val thread = Thread({ pumpLoop() }, "nycdesk-file-send")
        thread.isDaemon = true
        worker = thread
        thread.start()
    }

    /** 收工：取消进行中的传输（对端据此删掉 .part），停线程，关源。 */
    fun stop() {
        stopped = true
        wake()
        val thread = worker
        worker = null
        synchronized(lock) {
            if (sender.active) sender.cancel("client closed")
            receiver.cancel("client closed")
            pendingDownload = null
            pendingSource?.closeQuietly()
            pendingSource = null
        }
        publish()
        if (thread != null && thread !== Thread.currentThread()) {
            try {
                thread.join(STOP_JOIN_MS)
            } catch (_: InterruptedException) {
                Thread.currentThread().interrupt()
            }
        }
    }

    /**
     * 请求发送一份文件。**在推进线程上**算 SHA-256 并发 offer —— 调用方（UI 线程）立刻返回。
     *
     * 同一时刻只允许一次发送：协议的两端各有发送队列，但本端界面一次只摆一行，多份并发的
     * 进度条只会让人分不清哪个在动。第二份请求会如实排在当前传输之后吗？——不，会被拒绝并
     * 提示"先等当前这一份发完"，因为窗口信用是整条通道的，排队反而更慢。
     */
    fun send(
        source: FileSource,
        targetDir: String = "",
        /**
         * 失败后重试用：重新造一份同内容的源（源在失败时已经被关掉了）。
         *
         * 为什么由调用方给而不是控制器自己记路径：源可能是 content:// URI，也可能是
         * 应用私有目录里的文件 —— 只有调用方知道怎么再打开一次。
         */
        retryFactory: (() -> FileSource)? = null,
    ): Boolean {
        synchronized(lock) {
            if (sender.active || pendingSource != null) {
                source.closeQuietly()
                return false
            }
            // 上一份的收尾行先落进历史：紧接的 offer 会重新武装同一个 sender，等它换了
            // transferId 之后这里就再也认不出上一份是成功还是失败了。
            retireIfFinished()
            pendingSource = source
            pendingName = source.name
            pendingTargetDir = targetDir
            lastRetryFactory = retryFactory
            lastTargetDir = targetDir
            lastSampleMs = clock()
            lastSampleBytes = 0L
        }
        publish()
        wake()
        return true
    }

    /**
     * 暂停/继续当前这一份（只有独立文件通道支持）。
     *
     * 为什么返回 Boolean 而不是静默：会话内文件族**没有**这条消息，退回那条路时暂停按钮
     * 必须如实不可用，而不是点了没反应 —— 后者会让用户以为传输卡住了。
     */
    fun pause(id: String = ""): Boolean = sendControl(FileChannelMsg.Action.PAUSE, id)

    fun resume(id: String = ""): Boolean = sendControl(FileChannelMsg.Action.RESUME, id)

    private fun sendControl(action: FileChannelMsg.Action, id: String): Boolean {
        val transferId = synchronized(lock) {
            if (!sender.active) return false
            if (id.isNotEmpty() && id != sender.transferId) return false
            sender.transferId
        }
        if (transferId.isEmpty()) return false
        val sent = transport.sendControl(FileChannelMsg.control(transferId, action))
        if (sent) {
            synchronized(lock) {
                pausedTransferId = if (action == FileChannelMsg.Action.PAUSE) transferId else ""
            }
            publish()
        }
        return sent
    }

    /**
     * 对端推来的任务状态（`file_task_status`，只在独立文件通道上出现）。
     *
     * 只采纳**速率与暂停态**：字节数与阶段仍以本端状态机为准 —— 对端报的是它收到多少，
     * 比本端发出多少永远慢一点（在途字节），直接采纳会让进度条在暂停/恢复的边界上往回跳。
     */
    fun onTaskStatus(status: FileChannelMsg.TaskStatus) {
        synchronized(lock) {
            if (!sender.active || status.transferId != sender.transferId) return
            peerRateBps = status.rateBps
            peerPaused = status.state == "paused"
        }
        publish()
    }

    /**
     * 失败重试：用同一份源重新 offer。
     *
     * 续传起点由**对端**的 `.part` 决定（它回 file_accept.resume_from），本端不猜 ——
     * 猜错的后果是块偏移不连续，整份作废。
     */
    fun retry(id: String = ""): Boolean {
        val factory = synchronized(lock) {
            if (sender.active || pendingSource != null) return false
            // 只重试**那一条**：界面上的重试按钮带着行 id，点错了行不该把别的文件重发一遍。
            if (id.isNotEmpty() && id != retiredTransferId) return false
            lastRetryFactory ?: return false
        }
        val source = try {
            factory()
        } catch (_: Exception) {
            return false
        }
        return send(source, synchronized(lock) { lastTargetDir }, factory)
    }

    /** 用户取消当前这一份。 */
    fun cancel(id: String = "") {
        synchronized(lock) {
            if (sender.active && (id.isEmpty() || id == sender.transferId)) sender.cancel("user cancelled")
        }
        publish()
        wake()
    }

    /**
     * 请求下载远端一份文件（schema_rev 30 的 file_get）。
     *
     * 为什么不在这里直接收字节：file_get 只是"我要那一个"，字节由对端的 file_offer 起头
     * —— 窗口信用、块 CRC、整文件校验全部走 rev 21 那一条路（[FileReceiver]）。分成两步
     * 是因为对端可能拒绝（不存在 / 是目录 / 正在传别的），那时一个字节都不该发。
     *
     * @return false = 已有一份在传，或写队列发不出去（调用方据此提示，不假装已开始）。
     */
    /**
     * 这个文件名已有多少字节可以续（没有就 0）。
     *
     * 为什么要经过控制器问：`.part` 落在哪个目录只有它知道（`downloads`），而界面拿到的
     * 只是一个名字。file_get 的 offset 必须等于这个值 —— 对端按它发第一个块，我们按它
     * 开文件，两边差一个字节就是"块偏移不连续"。
     */
    fun resumeOffsetFor(name: String): Long {
        val dir = downloads ?: return 0L
        val part = File(dir, "$name.part")
        return if (part.isFile) part.length() else 0L
    }

    fun requestDownload(path: String, offset: Long = 0L): Boolean {
        synchronized(lock) {
            if (receiver.active || sender.active) return false
            pendingDownload = path
            if (!transport.sendControl(FileBrowseMsg.getRequest(path, offset))) {
                pendingDownload = null
                return false
            }
            return true
        }
    }

    /** 会话读线程转来的文件族消息。 */
    fun onFileInbound(message: FileInbound) {
        if (message is FileInbound.Offer) {
            if (message.direction != FileMsg.DIRECTION_HOST_TO_CLIENT) return
            synchronized(lock) {
                // 我点的那份（file_get 的回音）直接进接收端：用户已经在列表里选中了它，
                // 再让他点一次「接收」是多余的一步。
                val dir = downloads
                if (pendingDownload != null && dir != null && !receiver.active) {
                    pendingDownload = null
                    if (receiver.begin(message, dir)) {
                        publish()
                        wake()
                        return
                    }
                }
                offers.removeAll { it.id == message.transferId }
                offers += IncomingOffer(
                    id = message.transferId,
                    name = message.name,
                    size = message.size,
                    sha256 = message.sha256,
                    resumeFrom = message.resumeFrom,
                )
            }
            publish()
            wake()
            return
        }
        synchronized(lock) {
            sender.onInbound(message)
            when (message) {
                is FileInbound.Chunk -> receiver.onChunk(message)
                is FileInbound.Done -> receiver.onDone(message)
                is FileInbound.Cancel -> receiver.onCancel(message)
                else -> Unit
            }
        }
        publish()
        wake()
    }

    /** 对端的 file_get 失败回包：落成一行，而不是让列表里"点了没反应"。 */
    fun onDownloadFailure(path: String, errorCode: String, message: String) {
        synchronized(lock) { pendingDownload = null }
        val slash = path.lastIndexOf('/')
        addHistory(
            TransferRow(
                id = "",
                name = if (slash >= 0) path.substring(slash + 1) else path,
                totalBytes = 0,
                sentBytes = 0,
                stage = TransferStage.FAILED,
                detail = FileBrowseText.problem(errorCode, message),
                inbound = true,
            ),
        )
        publish()
    }

    /**
     * 对端要约的处置。
     *
     * 接受时把 wire `file_offer` 的 `sha256` 与 `resume_from` 原样交给接收端：整文件校验与
     * 续传起点都只认这两个值，丢了任何一个都会让落盘校验必失败（或从错误偏移续传）。
     * 拿不到可写目录或已有一份在收时如实回 `Unsupported` 并留一行原因 —— 假装接受之后
     * 一条 chunk 都写不出去，对端会一直等，而用户手里会有一个看起来"已接受"的记录。
     */
    fun decideOffer(id: String, accept: Boolean) {
        val offer = synchronized(lock) {
            offers.firstOrNull { it.id == id }.also { found ->
                if (found != null) offers.removeAll { it.id == id }
            }
        } ?: return
        if (accept) {
            val dir = downloads
            if (dir != null && receiver.begin(
                    FileInbound.Offer(
                        transferId = offer.id,
                        direction = FileMsg.DIRECTION_HOST_TO_CLIENT,
                        name = offer.name,
                        size = offer.size,
                        sha256 = offer.sha256,
                        resumeFrom = offer.resumeFrom,
                    ),
                    dir,
                )
            ) {
                wake()
                return
            }
            transport.sendControl(FileMsg.reject(offer.id, FileRejectReason.Unsupported))
            addHistory(
                TransferRow(
                    id = offer.id,
                    name = offer.name,
                    totalBytes = offer.size,
                    sentBytes = 0,
                    stage = TransferStage.CANCELLED,
                    detail = "接不下来：这台设备没有可写的应用目录（或已有一份在收）",
                    inbound = true,
                ),
            )
            publish()
            return
        }
        transport.sendControl(FileMsg.reject(offer.id, FileRejectReason.Denied))
        addHistory(
            TransferRow(
                id = offer.id,
                name = offer.name,
                totalBytes = offer.size,
                sentBytes = 0,
                stage = TransferStage.CANCELLED,
                detail = "已拒绝接收（原因 Denied）",
                inbound = true,
            ),
        )
        publish()
    }

    fun snapshot(): FileTransferSnapshot = synchronized(lock) {
        val rows = ArrayList<TransferRow>(history.size + 1)
        currentRowLocked()?.let { rows += it }
        receiveRowLocked()?.let { rows += it }
        rows += history
        FileTransferSnapshot(rows.take(maxHistory + 1), offers.toList())
    }

    /** 下载进行中的那一行。VERIFYING 只在"字节收齐、正在校验"时出现 —— 与上传同一套阶段。 */
    private fun receiveRowLocked(): TransferRow? {
        val state = receiver.snapshot ?: return null
        if (!state.active) return null
        val verifying = state.total > 0 && state.received >= state.total
        return TransferRow(
            id = state.id,
            name = state.name,
            totalBytes = state.total,
            sentBytes = state.received,
            stage = if (verifying) TransferStage.VERIFYING else TransferStage.SENDING,
            inbound = true,
        )
    }

    private fun pumpLoop() {
        while (!stopped) {
            var progressed = false
            var received: ReceivedFile? = null
            synchronized(lock) {
                val pending = pendingSource
                if (pending != null) {
                    pendingSource = null
                    progressed = beginLocked(pending)
                } else if (sender.active) {
                    progressed = sender.pump()
                } else if (receiver.active) {
                    // 接收端与发送端共用这条推进线程：两边都在写盘/读盘，串行反而更可预测，
                    // 而且窗口信用决定它们不会同时是大忙人。
                    val outcome = receiver.pump()
                    progressed = outcome.progressed
                    received = outcome.result
                } else {
                    sampleRateLocked()
                }
            }
            val done = received
            if (done != null) addHistory(receivedRow(done))
            publish()
            if (retireIfFinished()) publish()
            if (progressed) continue
            // 接收端也要算进"忙"：它每半个窗口才发一条 accept，空转间隔取 100ms 会让
            // 下载速度被节拍卡住（4 MiB 窗口 / 0.1s = 40 MB/s 的上限，不是链路的上限）。
            val busy = synchronized(lock) {
                sender.active || pendingSource != null || hashing || receiver.active
            }
            idleSleep(if (busy) IDLE_SLEEP_MS else DEEP_IDLE_MS)
        }
    }

    /** 叫醒推进线程：新请求、入站消息、取消都要立刻生效，不该等空闲轮询周期。 */
    private fun wake() {
        synchronized(wakeLock) {
            wakeRequested = true
            wakeLock.notifyAll()
        }
    }

    /** 空闲等待：被 [wake] 提前叫醒；不响应 interrupt（见 [wakeLock] 的说明）。 */
    private fun idleSleep(ms: Long) {
        synchronized(wakeLock) {
            if (!wakeRequested && !stopped) {
                try {
                    wakeLock.wait(ms)
                } catch (_: InterruptedException) {
                    // 吞掉中断：FileChannel 读盘期间被 interrupt 会关掉 fd。
                }
            }
            wakeRequested = false
        }
    }

    /** 算校验值 → 发 offer。返回 true = 这一拍往前走了。 */
    private fun beginLocked(source: FileSource): Boolean {
        currentName = pendingName.ifBlank { source.name }
        currentTotal = source.size
        hashing = true
        val sha = try {
            hasher(source)
        } catch (e: IOException) {
            hashing = false
            retire(TransferRow(
                id = "",
                name = currentName,
                totalBytes = currentTotal,
                sentBytes = 0,
                stage = TransferStage.FAILED,
                detail = FileTransferText.failure(
                    FileSendFailure.SourceBroken(e.message ?: e.javaClass.simpleName),
                ),
            ))
            source.closeQuietly()
            return true
        }
        hashing = false
        val ok = sender.offer(source, sha, targetDir = pendingTargetDir)
        if (!ok) {
            source.closeQuietly()
            val failure = sender.failure
            if (failure != null) {
                retire(TransferRow(
                    id = sender.transferId,
                    name = currentName,
                    totalBytes = currentTotal,
                    sentBytes = 0,
                    stage = TransferStage.FAILED,
                    detail = FileTransferText.failure(failure),
                ))
            }
            return true
        }
        return true
    }

    /** 传输结束就把这一行从「当前」搬到历史里：失败的那一行必须留在面板上，而不是消失。 */
    private fun retireIfFinished(): Boolean {
        var retireRow: TransferRow? = null
        synchronized(lock) {
            if (sender.active || sender.transferId.isEmpty() || sender.transferId == retiredTransferId) {
                return false
            }
            if (hashing || pendingSource != null) return false
            val failure = sender.failure
            val row = TransferRow(
                id = sender.transferId,
                name = currentName.ifBlank { sender.name },
                totalBytes = currentTotal,
                sentBytes = sender.sentBytes,
                stage = when (sender.state) {
                    FileSender.State.Done -> TransferStage.DONE
                    FileSender.State.Cancelled -> TransferStage.CANCELLED
                    FileSender.State.Failed -> TransferStage.FAILED
                    else -> return false
                },
                detail = failure?.let { FileTransferText.failure(it) } ?: "",
                rateBytesPerSecond = rateBytesPerSecond,
            )
            if (row.id.isNotEmpty()) {
                retiredTransferId = row.id
                retireRow = row
            }
        }
        val retired = retireRow ?: return false
        addHistory(retired)
        return true
    }

    private fun retire(row: TransferRow) {
        addHistory(row)
    }

    /**
     * 一次下载的结局行。成功时 detail 是**用户能看到的落盘路径**（应用专属目录）——
     * "下载成功"而不说存在哪，用户下一步只能去翻文件管理器。
     */
    private fun receivedRow(result: ReceivedFile): TransferRow = if (result.ok) {
        TransferRow(
            id = result.id,
            name = result.name,
            totalBytes = result.size,
            sentBytes = result.size,
            stage = TransferStage.DONE,
            detail = "已保存到 " + result.path,
            inbound = true,
        )
    } else {
        TransferRow(
            id = result.id,
            name = result.name,
            totalBytes = result.size,
            sentBytes = result.size,
            stage = TransferStage.FAILED,
            detail = result.detail.ifBlank { "接收失败" },
            inbound = true,
        )
    }

    private fun addHistory(row: TransferRow) {
        synchronized(lock) {
            history.removeAll { it.id == row.id && row.id.isNotEmpty() }
            history.addFirst(row)
            while (history.size > maxHistory) history.removeLast()
        }
    }

    private fun currentRowLocked(): TransferRow? {
        if (hashing) {
            return TransferRow(
                id = "",
                name = currentName.ifBlank { pendingName },
                totalBytes = currentTotal,
                sentBytes = 0,
                stage = TransferStage.HASHING,
            )
        }
        // 收过尾的 transfer 不再有「当前行」：面板上它只以历史行的身份存在。判据同样是
        // [retiredTransferId] 而不是「历史里还在不在」—— 被挤出的行会以「当前行」的身份复活。
        if (sender.transferId.isEmpty() || sender.transferId == retiredTransferId) return null
        val stage = when (sender.state) {
            FileSender.State.Offering -> TransferStage.OFFERING
            FileSender.State.Sending ->
                if (sender.awaitingVerify) TransferStage.VERIFYING else TransferStage.SENDING
            FileSender.State.Done -> TransferStage.DONE
            FileSender.State.Failed -> TransferStage.FAILED
            FileSender.State.Cancelled -> TransferStage.CANCELLED
            FileSender.State.Idle -> return null
        }
        val total = if (sender.totalBytes > 0) sender.totalBytes else currentTotal
        val remaining = (total - sender.sentBytes).coerceAtLeast(0L)
        val paused = isPausedLocked(sender.transferId)
        val rate = effectiveRateLocked()
        return TransferRow(
            id = sender.transferId,
            name = currentName.ifBlank { sender.name },
            totalBytes = total,
            sentBytes = sender.sentBytes,
            stage = stage,
            detail = sender.failure?.let { FileTransferText.failure(it) } ?: "",
            rateBytesPerSecond = if (paused) 0L else rate,
            etaMs = if (!paused && rate > 0) remaining * 1000L / rate else 0L,
            paused = paused,
            // 被对端拒绝/对端中止/本机取消都不给重试：重试只会得到同一个结果，
            // 而"重试"按钮会让人以为再点一次就能过。源文件读不出来才值得重试。
            retryable = stage == TransferStage.FAILED && sender.failure is FileSendFailure.SourceBroken,
        )
    }

    /**
     * 暂停态以**对端确认**为准；本端刚发过暂停、对端还没回时先按暂停显示 ——
     * 否则用户点了暂停、进度条还在涨，会以为按钮没接上。
     */
    private fun isPausedLocked(transferId: String): Boolean =
        peerPaused || (pausedTransferId.isNotEmpty() && pausedTransferId == transferId)

    /**
     * 对端报的速率比本端按"已入队字节"算的更接近线上真实值（独立连接上没人给它报
     * 链路速率，本端那份是估算）。对端报了就用它的。
     */
    private fun effectiveRateLocked(): Long = if (peerRateBps > 0) peerRateBps else rateBytesPerSecond

    /** 速率按 ~500ms 一档采样并做 0.4 的指数平滑：单块抖动不该让「剩余时间」来回跳。 */
    private fun sampleRateLocked() {
        val now = clock()
        val bytes = sender.sentBytes
        val elapsed = now - lastSampleMs
        if (elapsed < RATE_SAMPLE_MS) return
        val delta = (bytes - lastSampleBytes).coerceAtLeast(0L)
        val instant = delta * 1000L / elapsed
        rateBytesPerSecond = if (rateBytesPerSecond <= 0L) {
            instant
        } else {
            (rateBytesPerSecond * 6L + instant * 4L) / 10L
        }
        lastSampleMs = now
        lastSampleBytes = bytes
    }

    /**
     * 推一份快照给 UI。
     *
     * 节奏卡在 ~150ms：传输中每拍都在变，而 250 次/秒的界面重建既没有信息量，又会跟
     * 视频解码抢主线程。阶段变化（含对端要约）**立刻**推，不受这个节奏限制 ——
     * "对方想发文件"晚 150ms 才出现，用户会觉得点了没反应。
     */
    private fun publish() {
        val snap = snapshot()
        val now = clock()
        val key = snap.rows.joinToString("|") { "${it.id}:${it.stage}" } + "#" + snap.offers.size
        if (key == lastPublishKey && now - lastPublishMs < PUBLISH_INTERVAL_MS) return
        lastPublishKey = key
        lastPublishMs = now
        onChanged(snap)
    }

    companion object {
        /** 窗口耗尽时的空转间隔：1ms 在 Windows 上实为 15.6ms，4ms 留一点余量给对端的信用包。 */
        const val IDLE_SLEEP_MS: Long = 4L

        /** 速率采样窗口。 */
        const val RATE_SAMPLE_MS: Long = 500L

        /** 没有传输在跑时的轮询周期：醒着只为接住下一次 send() 的叫醒。 */
        const val DEEP_IDLE_MS: Long = 100L

        /** stop() 等推进线程退出的上限：它每拍最多读 512 KB，正常几十毫秒就退出。 */
        const val STOP_JOIN_MS: Long = 1_000L

        /** 进度推送的最小间隔（阶段变化不受它限制）。 */
        const val PUBLISH_INTERVAL_MS: Long = 150L

        /** 整文件 SHA-256：按 1 MB 顺序读，读不满（文件被截短）如实抛错。 */
        fun sha256Of(source: FileSource): ByteArray {
            val digest = MessageDigest.getInstance("SHA-256")
            var offset = 0L
            while (offset < source.size) {
                val want = minOf(HASH_READ_BYTES.toLong(), source.size - offset).toInt()
                val chunk = source.read(offset, want)
                if (chunk.isEmpty()) throw IOException("计算校验值时读取失败 @$offset")
                digest.update(chunk)
                offset += chunk.size
            }
            return digest.digest()
        }

        private const val HASH_READ_BYTES = 1024 * 1024
    }
}
