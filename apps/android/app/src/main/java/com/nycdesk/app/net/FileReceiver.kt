package com.nycdesk.app.net

import com.nycdesk.app.protocol.Crc32c
import com.nycdesk.app.protocol.FileInbound
import com.nycdesk.app.protocol.FileMsg
import java.io.File
import java.io.IOException
import java.io.RandomAccessFile
import java.security.MessageDigest
import java.util.Locale

/** 一次收到的文件。`path` 为空 = 失败，[detail] 是原因；成功时 `path` 是用户能看到的落盘路径。 */
data class ReceivedFile(
    val id: String,
    val name: String,
    val path: String,
    val size: Long,
    val detail: String = "",
) {
    val ok: Boolean get() = path.isNotEmpty()
}

/** 接收侧的实时进度（界面一行）。 */
data class ReceiveSnapshot(
    val id: String,
    val name: String,
    val total: Long,
    val received: Long,
    val active: Boolean,
)

/**
 * 一次 [FileReceiver.pump] 的产出：这一拍有没有推进，以及（恰好在这一拍落定的）结局。
 *
 * 为什么把结局作为返回值而不是一个可反复取的 `takeResult()`：结局只能被消费一次，
 * 而"取走"这个动作本身要有唯一的地方 —— 返回值天然就是一次性的，调用方不可能漏搬或搬两次。
 */
data class PumpOutcome(
    val progressed: Boolean,
    val result: ReceivedFile? = null,
)

/**
 * 文件接收端（schema_rev 21 的 offer/accept/chunk/done/cancel 的**接收**方向）。
 *
 * 为什么这一版才写它：rev 21 只做了「手机 → 电脑」。下载（电脑 → 手机）是 NYCD-234 的
 * 目标之一，而它必须在手机上有一套与 native `file_transfer.cpp` **同一口径**的状态机：
 * 窗口信用、块 CRC、整文件 SHA-256、.part 续传、原子改名。少任何一条都会表现为
 * 「看起来下载成功，文件却是坏的」。
 *
 * 线程纪律（决定了这个类的形状）：
 *   * [begin]/[onChunk]/[onDone]/[onCancel] 在**会话读线程**上被调用，只入队、不碰磁盘 ——
 *     64 KB 一次写盘在闪存上要几毫秒，而读线程同时在组视频帧，卡住它用户看到的是掉帧；
 *   * [pump] 在控制器的推进线程上调用，真正的打开/写盘/校验/改名都在这里；
 *   * 入队量由**信用窗口**天然限住：先不确认就不给新的额度，对端也就发不出更多 ——
 *     所以队列不会无限涨，不需要额外的背压机制。
 *
 * 流控口径与 native 完全一致：每消费半个窗口重发一条 accept（resume_from = 已写字节数，
 * window_bytes = 额度）；**最后一条 accept 的 window_bytes = 0** 是"已校验并落盘"的确认，
 * 发送端只有收到它才算成功。
 *
 * 结构：这一层只加锁与转发，状态机在 [ReceiveState]（它假设调用方已持锁）。分开的理由是
 * 「公开 API」与「一次接收的状态」本来就是两件事，而 detekt 的 TooManyFunctions 正好也
 * 只在"一个类什么都会"时响。
 */
class FileReceiver(
    private val transport: FileTransport,
) {
    private val lock = Any()
    private val state = ReceiveState(transport)

    /** 有没有一份在收（读线程只读这个标志决定要不要转发消息）。 */
    val active: Boolean get() = synchronized(lock) { state.active }

    val transferId: String get() = synchronized(lock) { state.id }

    /** 开始接收一条 offer。同一时刻只收一份（窗口信用是整条通道的，排队只会更慢）。 */
    fun begin(offer: FileInbound.Offer, directory: File): Boolean =
        synchronized(lock) { state.begin(offer, directory) }

    fun onChunk(chunk: FileInbound.Chunk) = synchronized(lock) { state.onChunk(chunk) }

    fun onDone(done: FileInbound.Done) = synchronized(lock) { state.onDone(done) }

    fun onCancel(cancel: FileInbound.Cancel) =
        synchronized(lock) { state.cancel(cancel.reason, notifyPeer = false) }

    /** 本端取消：告诉对端（它据此删 .part）并删掉自己的半截文件。 */
    fun cancel(reason: String) = synchronized(lock) { state.cancel(reason, notifyPeer = true) }

    /** 推进线程每拍调用一次。 */
    fun pump(): PumpOutcome = synchronized(lock) { state.pump() }

    val snapshot: ReceiveSnapshot? get() = synchronized(lock) { state.snapshot() }
    companion object {
        /** 信用窗口：4 MiB（与 native kFileWindowBytes 同一个数）。 */
        const val WINDOW_BYTES: Long = 4L * 1024L * 1024L

        /** 整文件 SHA-256：按 1 MB 顺序读（与发送端的算法同一台机器，读满才算数）。 */
        @Throws(IOException::class)
        fun sha256Of(file: File): ByteArray {
            val digest = MessageDigest.getInstance("SHA-256")
            file.inputStream().use { input ->
                val buffer = ByteArray(1024 * 1024)
                while (true) {
                    val got = input.read(buffer)
                    if (got < 0) break
                    digest.update(buffer, 0, got)
                }
            }
            return digest.digest()
        }
    }
}

/**
 * 一次接收的状态机（调用方负责持锁）。
 *
 * 所有"写盘/校验/改名"都在这里，而"消息怎么进来"在 [FileReceiver] —— 前者是状态，后者是
 * 线程与入口。
 */
private class ReceiveState(private val transport: FileTransport) {
    enum class Stage { Idle, Opening, Receiving, Verifying, Done, Failed }

    sealed class Item {
        data class Bytes(val offset: Long, val data: ByteArray, val crc32c: Long) : Item()
        data class Finish(val size: Long, val sha256: ByteArray, val sentOk: Boolean) : Item()
    }

    var stage = Stage.Idle
        private set
    var id = ""
        private set
    private var name = ""
    private var total = 0L
    private var expectedSha = ByteArray(0)
    private var expectedResume = 0L
    private var directory: File? = null
    private var part: RandomAccessFile? = null
    private var partFile: File? = null
    private var received = 0L
    private var credited = 0L
    private val pending = ArrayDeque<Item>()
    private var result: ReceivedFile? = null

    val active: Boolean
        get() = stage == Stage.Opening || stage == Stage.Receiving || stage == Stage.Verifying

    fun begin(offer: FileInbound.Offer, directory: File): Boolean {
        if (active) return false
        stage = Stage.Opening
        id = offer.transferId
        name = offer.name
        total = offer.size.coerceAtLeast(0L)
        expectedSha = offer.sha256
        expectedResume = offer.resumeFrom.coerceAtLeast(0L)
        this.directory = directory
        part = null
        partFile = null
        received = 0L
        credited = 0L
        pending.clear()
        result = null
        return true
    }

    fun onChunk(chunk: FileInbound.Chunk) {
        if (chunk.transferId != id || stage != Stage.Receiving) return
        pending.addLast(Item.Bytes(chunk.offset, chunk.data, chunk.crc32c))
    }

    fun onDone(done: FileInbound.Done) {
        if (done.transferId != id || stage != Stage.Receiving) return
        pending.addLast(Item.Finish(done.size, done.sha256, done.ok))
    }

    /**
     * 中止。两个入口共用一份实现（[notifyPeer] 区分"对端让我停"与"我要停"）：
     * 处置完全相同 —— 删 .part、留一行结局；只有"要不要再回一条 cancel"不同。
     */
    fun cancel(reason: String, notifyPeer: Boolean) {
        if (stage != Stage.Opening && stage != Stage.Receiving && stage != Stage.Verifying) return
        if (notifyPeer) {
            transport.sendControl(FileMsg.cancel(id, reason.ifBlank { "receiver cancelled" }))
        }
        failLocked(reason.ifBlank { "已取消" })
    }

    fun pump(): PumpOutcome {
        val progressed = when (stage) {
            Stage.Opening -> openLocked()
            Stage.Receiving -> drainLocked()
            else -> false
        }
        val landed = result
        result = null
        return PumpOutcome(progressed, landed)
    }

    fun snapshot(): ReceiveSnapshot? {
        if (stage == Stage.Idle) return null
        return ReceiveSnapshot(id = id, name = name, total = total, received = received, active = active)
    }

    private fun openLocked(): Boolean {
        stage = Stage.Receiving
        val dir = directory
        if (dir == null) {
            failLocked("没有可写的目录（应用专属目录拿不到）")
            return true
        }
        if (!isSafeName(name)) {
            // 只接受基名：含路径成分/控制字符的名字必须拒，而不是"帮他挑个名字"——
            // 静默改写会把"对端想写别人家目录"变成"我们替他做了决定"。
            failLocked("文件名不安全：$name")
            return true
        }
        if (!dir.exists() && !dir.mkdirs()) {
            failLocked("无法创建下载目录：${dir.absolutePath}")
            return true
        }
        val target = File(dir, "$name.part")
        return try {
            val handle = RandomAccessFile(target, "rw")
            // 续传起点必须与**对端实际会发的起点**一致，也就是 offer 里的 resume_from
            // （它来自我们那条 file_get 的 offset）。不一致的两种情形都整份作废从头收：
            //   * 残留比 offer 声明的起点长/短 —— 续上去会拼出坏文件；
            //   * 残留比目标文件还大 —— 说明同一文件变小了。
            // 从 0 重来时只需要这一条 accept：发送端要等信用才发第一块，所以它此刻还没发过
            // 任何字节，收到 resume_from=0 不会去"倒带"。
            var resume = handle.length()
            if (resume != expectedResume || resume > total) {
                handle.setLength(0)
                resume = 0L
            }
            handle.seek(resume)
            part = handle
            partFile = target
            received = resume
            credited = resume
            sendAccept(transport, id, resume, FileReceiver.WINDOW_BYTES)
            true
        } catch (e: IOException) {
            failLocked("打不开目标文件：${e.message ?: e.javaClass.simpleName}")
            true
        }
    }

    private fun drainLocked(): Boolean {
        var progressed = false
        while (pending.isNotEmpty()) {
            when (val item = pending.removeFirst()) {
                is Item.Bytes -> {
                    if (item.offset != received) {
                        failLocked("块偏移不连续（收到 ${item.offset}，期望 $received）")
                        return true
                    }
                    // Crc32c.of 返回 Int（带符号），wire 上是 u32：按无符号比较。
                    val actual = Crc32c.of(item.data).toLong() and 0xFFFFFFFFL
                    if (actual != item.crc32c) {
                        failLocked("块校验失败（CRC32C 不符）")
                        return true
                    }
                    val handle = part ?: run {
                        failLocked("目标文件已关闭")
                        return true
                    }
                    try {
                        handle.write(item.data)
                    } catch (e: IOException) {
                        failLocked("写盘失败：${e.message ?: e.javaClass.simpleName}")
                        return true
                    }
                    received += item.data.size
                    if (received - credited >= FileReceiver.WINDOW_BYTES / 2) {
                        // 累计确认：resume_from = 已写到的偏移，window = 还能再收多少。
                        sendAccept(transport, id, received, FileReceiver.WINDOW_BYTES)
                        credited = received
                    }
                    progressed = true
                }
                is Item.Finish -> {
                    stage = Stage.Verifying
                    verifyAndLandLocked(item)
                    return true
                }
            }
        }
        return progressed
    }

    /**
     * 收齐后的校验与落盘。**成功只有一个判据**：大小、SHA-256 都对，且改名成功。
     *
     * 只在这里发最后那条 `window=0` 的 accept —— 发送端据此才把这一份标成"已到位"；
     * 提前发会让用户看到成功而磁盘上还是半份文件。
     */
    private fun verifyAndLandLocked(finish: Item.Finish) {
        val file = partFile
        val handle = part
        if (file == null || handle == null) {
            failLocked("没有可校验的目标文件")
            return
        }
        if (!finish.sentOk) {
            failLocked("发送端报告未完整发出")
            return
        }
        try {
            handle.close()
        } catch (_: IOException) {
        }
        part = null
        val dir = directory
        if (finish.size != total || received != total || dir == null) {
            failLocked("大小不符（收到 $received，声明 $total）")
            return
        }
        val landed = landReceivedFile(
            Landing(
                partFile = file,
                expectedSize = total,
                expectedSha = expectedSha,
                directory = dir,
                name = name,
                transferId = id,
            ),
        )
        if (landed.path.isEmpty()) {
            failLocked(landed.detail)
            return
        }
        received = total
        stage = Stage.Done
        sendAccept(transport, id, total, 0)
        result = ReceivedFile(id = id, name = name, path = landed.path, size = total)
    }

    private fun failLocked(reason: String) {
        stage = Stage.Failed
        try {
            part?.close()
        } catch (_: IOException) {
        }
        part = null
        val file = partFile
        partFile = null
        if (file != null && file.exists() && !file.delete()) {
            // 删不掉（被占用/只读）不是"成功"：把残留路径说清楚，用户自己能清。
            result = ReceivedFile(
                id = id,
                name = name,
                path = "",
                size = received,
                detail = "$reason（临时文件未能删除：${file.absolutePath}）",
            )
            return
        }
        result = ReceivedFile(id = id, name = name, path = "", size = received, detail = reason)
    }

}

/**
 * 名字安检（与 native `IsSafeFileName` 同一口径）：只接受基名。
 *
 * 拒绝而不是改写 —— 改写会把"对端想写别人家目录"变成"我们替他挑了个名字"，日志里再也
 * 看不出这是一次尝试。
 */
private fun isSafeName(value: String): Boolean {
    if (value.isBlank() || value.length > 255) return false
    if (value == "." || value == "..") return false
    for (character in value) {
        val code = character.code
        if (code < 0x20 || code == 0x7F) return false
        if (character in UNSAFE_NAME_CHARS) return false
    }
    if (value.endsWith(" ") || value.endsWith(".")) return false
    return !isReservedBaseName(stemOf(value))
}

/** 词干（最后一个点之前）——与 native `StemOf` 逐字对应，点开头/无点都取整串。 */
private fun stemOf(value: String): String {
    val dot = value.lastIndexOf('.')
    return if (dot <= 0) value else value.substring(0, dot)
}

/**
 * Windows 保留设备名：CON / PRN / AUX / NUL / COM1-9 / LPT1-9（与 native
 * `IsReservedBaseName` 同一张表）。
 *
 * 为什么在 ext4 上也要拒：今天它只是一个普通文件名，但这条安检的契约是"两端同一口径"，
 * 口径分叉过一次之后不会有人记得"Android 当时不管这个"；等落盘代码换平台时它就是真缺陷。
 */
private fun isReservedBaseName(stem: String): Boolean {
    val upper = stem.uppercase(Locale.ROOT)
    if (upper in RESERVED_DEVICE_NAMES) return true
    if (upper.length != 4) return false
    if (!upper.startsWith("COM") && !upper.startsWith("LPT")) return false
    return upper[3] in '1'..'9'
}

/** 四个没有数字后缀的保留设备名（COM/LPT 那组另有数字位判定）。 */
private val RESERVED_DEVICE_NAMES = setOf("CON", "PRN", "AUX", "NUL")

/** Windows 非法字符 + 路径分隔符/冒号（NTFS 数据流）：一条串比一条长条件好读也好改。 */
private const val UNSAFE_NAME_CHARS = "/\\:*?\"<>|"

/** 信用更新（与 native 同一条口径：resume_from = 已写偏移，window = 还能再收多少）。 */
private fun sendAccept(
    transport: FileTransport,
    transferId: String,
    resumeFrom: Long,
    windowBytes: Long,
) {
    transport.sendControl(FileMsg.accept(transferId, resumeFrom, windowBytes))
}

/** 落盘结局：[path] 非空 = 已改名成功；否则 [detail] 是原因。 */
private class LandResult(val path: String, val detail: String)

/** 一次落盘要的全部输入（一个参数就够，省得把六个值按位置传错一个）。 */
private class Landing(
    val partFile: File,
    val expectedSize: Long,
    val expectedSha: ByteArray,
    val directory: File,
    val name: String,
    val transferId: String,
)

/**
 * 校验并落盘：大小 → 整文件 SHA-256 → 原子改名（重名换后缀，绝不覆盖）。
 *
 * 为什么放在类外：它是"给定文件与期望值，回答落没落成"的纯函数（只碰磁盘），
 * 而接收状态机只关心结局。分开之后 Success 判据只有一处：**校验通过且改名成功**。
 */
private fun landReceivedFile(landing: Landing): LandResult {
    val file = landing.partFile
    if (file.length() != landing.expectedSize) {
        return LandResult("", "大小不符（磁盘上是 ${file.length()}，声明 ${landing.expectedSize}）")
    }
    val digest = try {
        FileReceiver.sha256Of(file)
    } catch (e: IOException) {
        return LandResult("", "校验值读不出来：${e.message ?: e.javaClass.simpleName}")
    }
    if (!digest.contentEquals(landing.expectedSha)) {
        return LandResult("", "整文件校验失败（SHA-256 不符），已丢弃这次的临时文件")
    }
    val target = uniqueTarget(File(landing.directory, landing.name), landing.transferId)
    if (!file.renameTo(target)) {
        return LandResult("", "改名失败（目标可能被占用）：${target.absolutePath}")
    }
    return LandResult(target.absolutePath, "")
}

/**
 * 重名不覆盖：`report.pdf` → `report (1).pdf` → …（与 native 的落盘口径同一套）。
 *
 * 为什么也在类外：它只依赖"这个目录里已有什么"，与接收状态机无关。
 */
private fun uniqueTarget(candidate: File, transferId: String): File {
    if (!candidate.exists()) return candidate
    val fileName = candidate.name
    val dot = fileName.lastIndexOf('.')
    val stem = if (dot > 0) fileName.substring(0, dot) else fileName
    val ext = if (dot > 0) fileName.substring(dot) else ""
    for (index in 1..MAX_NAME_SUFFIX) {
        val next = File(candidate.parentFile, "$stem ($index)$ext")
        if (!next.exists()) return next
    }
    return File(candidate.parentFile, "$stem-${transferId.take(8)}$ext")
}

/** 重名后缀的上限：超过就带 transfer_id 兜底（绝不覆盖已有文件）。 */
private const val MAX_NAME_SUFFIX = 999
