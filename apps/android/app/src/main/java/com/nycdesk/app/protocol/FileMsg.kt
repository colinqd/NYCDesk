package com.nycdesk.app.protocol

/**
 * 文件互传族的六条会话消息（schema_rev 21，id 26..31）：`protocol/schema/protocol.toml`
 * 的 [session.file_offer] 起那一段是唯一事实源。
 *
 * 为什么单独一个文件而不是塞进 [Msg]：Msg 是「主控端会主动发的那些」的出站构造器，而
 * 文件族是**双向对称**的六条消息 —— 同一组键既要能编码、也要能解析。放在一起之后，
 * 任何一次出站字段改动都会顺手改到解析路径，而这两边错一个键的后果是「对端认不出来，
 * 静默忽略」：表现为传输永远停在 offer 阶段，两端日志都干净。
 *
 * 为什么判别用「键集合」而不是 envelope 里的 id：会话消息线上是**裸 JSON**（没有
 * id/body 信封，见 Msg.inputFrame 的说明），对端只能看有哪些键。判别顺序与 native
 * `protocol_dispatch.hpp:ClassifyFileMessage` 逐条对齐 —— 两端各写一份不同的判据，
 * 就是「同一条消息在两边被解释成两件事」的起点。
 */
object FileMsg {
    // ---- MsgID（schema [session.file_*].id）；判别不走它们，只用于日志与断言 ----
    const val OFFER: Int = 26
    const val ACCEPT: Int = 27
    const val REJECT: Int = 28
    const val CHUNK: Int = 29
    const val DONE: Int = 30
    const val CANCEL: Int = 31

    /**
     * 能力位（rev 21 明文规定的裸名，与宿主既有的 `input` / `video` / `camera` 同一种写法，
     * 前缀白名单只管带冒号的类别位）。
     */
    const val CAP_FILE_TRANSFER: String = "file_transfer"

    /** `file_offer.direction` 的 wire 值：与 `direction_hint` 同一套小写名字。 */
    const val DIRECTION_CLIENT_TO_HOST: String = "client_to_host"
    const val DIRECTION_HOST_TO_CLIENT: String = "host_to_client"

    /**
     * 单块上限 64 KB（schema 明文）。
     *
     * 它同时是**让路粒度**：一块在慢链路上要几百毫秒，发送端每轮只发有限字节就把控制权
     * 让回会话循环，输入才不会排在整份文件后面。
     */
    const val CHUNK_BYTES: Int = 64 * 1024

    /**
     * 一次上传的 offer。方向恒为 `client_to_host`（本端是主控端），所以不再作为参数 ——
     * 多一个参数就多一种把 direction 传错、让对端按"主机在给我发文件"处理的可能。
     */
    fun offer(
        transferId: String,
        name: String,
        size: Long,
        sha256: ByteArray,
        targetDir: String = "",
    ): String {
        val body = linkedMapOf<String, Any?>(
            "transfer_id" to transferId,
            "direction" to DIRECTION_CLIENT_TO_HOST,
            "name" to name,
            "size" to size.coerceAtLeast(0L),
            "sha256" to Base64.encode(sha256),
            "resume_from" to 0L,
        )
        // schema_rev 30：上传要落到**用户在远端列表里选中的那个目录**。空 = 不带键 = 老行为
        // （落进被控端的接收目录），与生成物"可选空字符串整键省略"同一口径。
        if (targetDir.isNotEmpty()) {
            body["target_dir"] = targetDir
        }
        return Json.stringify(body)
    }

    /** 接收端同意接传 / 更新信用：`resume_from` 是**它认可的**起点，`window_bytes` 是还能再收多少。 */
    fun accept(transferId: String, resumeFrom: Long, windowBytes: Long): String =
        Json.stringify(
            Json.obj(
                "transfer_id" to transferId,
                "resume_from" to resumeFrom.coerceAtLeast(0L),
                "window_bytes" to windowBytes.coerceIn(0L, 0xFFFFFFFFL),
            ),
        )

    fun reject(transferId: String, reason: FileRejectReason): String =
        Json.stringify(
            Json.obj("transfer_id" to transferId, "reason" to reason.wire),
        )

    /**
     * 一块数据。[crc32c] 必须与 [data] 逐字节对应，由本函数计算而不是由调用方传进来：
     * 传参就只能靠每个调用点记得算，而算漏的表现是「对端收到好块却判成坏块」。
     */
    fun chunk(transferId: String, offset: Long, data: ByteArray): String {
        require(data.isNotEmpty() && data.size <= CHUNK_BYTES) {
            "file_chunk 数据长度必须在 1..${CHUNK_BYTES} 之间：${data.size}"
        }
        return Json.stringify(
            Json.obj(
                "transfer_id" to transferId,
                "offset" to offset.coerceAtLeast(0L),
                "data" to Base64.encode(data),
                // u32 在 wire 上是无符号十进制：Kotlin Int 是带符号的，直接写会出现负数。
                "crc32c" to (Crc32c.of(data).toLong() and 0xFFFFFFFFL),
            ),
        )
    }

    fun done(transferId: String, size: Long, sha256: ByteArray, ok: Boolean): String =
        Json.stringify(
            Json.obj(
                "transfer_id" to transferId,
                "size" to size.coerceAtLeast(0L),
                "sha256" to Base64.encode(sha256),
                "ok" to ok,
            ),
        )

    /** `reason` 是人类可读文本，协议明文规定不做机器分支（分类没有消费者）。 */
    fun cancel(transferId: String, reason: String): String =
        Json.stringify(
            Json.obj("transfer_id" to transferId, "reason" to reason),
        )

    /**
     * 把一条裸 JSON 解成文件族消息；不是文件族返回 null。
     *
     * 判别顺序照抄 native：先各条独有的键（crc32c / ok / window_bytes），再 offer 的
     * direction+name，最后靠 reason **能否解析成 FileRejectReason** 分开 reject 与 cancel。
     */
    fun parse(text: String): FileInbound? {
        if (!text.startsWith("{") || !text.contains("\"transfer_id\"")) return null
        val root = try {
            Json.parse(text) as? Map<*, *> ?: return null
        } catch (_: RuntimeException) {
            return null
        }
        val transferId = root.str("transfer_id") ?: return null
        if (root["crc32c"] != null) {
            val data = root.str("data")?.let { Base64.decode(it) } ?: return null
            return FileInbound.Chunk(
                transferId = transferId,
                offset = root.long("offset") ?: return null,
                data = data,
                crc32c = (root.long("crc32c") ?: return null) and 0xFFFFFFFFL,
            )
        }
        if (root["ok"] != null) {
            return FileInbound.Done(
                transferId = transferId,
                size = root.long("size") ?: return null,
                sha256 = root.str("sha256")?.let { Base64.decode(it) } ?: return null,
                ok = root["ok"] as? Boolean ?: return null,
            )
        }
        if (root["window_bytes"] != null) {
            return FileInbound.Accept(
                transferId = transferId,
                resumeFrom = root.long("resume_from") ?: return null,
                windowBytes = root.long("window_bytes") ?: return null,
            )
        }
        if (root["direction"] != null && root["name"] != null) {
            return FileInbound.Offer(
                transferId = transferId,
                direction = root.str("direction") ?: return null,
                name = root.str("name") ?: return null,
                size = root.long("size") ?: return null,
                sha256 = root.str("sha256")?.let { Base64.decode(it) } ?: return null,
                resumeFrom = root.long("resume_from") ?: 0L,
            )
        }
        val reason = root.str("reason") ?: return null
        val parsed = FileRejectReason.fromWire(reason)
        return if (parsed != null) {
            FileInbound.Reject(transferId, parsed)
        } else {
            FileInbound.Cancel(transferId, reason)
        }
    }
}

/**
 * `FileRejectReason`（schema [enums]，wire 值就是成员名本身）。
 *
 * 五个原因对应**五种不同的用户动作**（换目录 / 开授权 / 稍后重试 / 放弃 / 升级对端），
 * 所以这里只能是枚举：一旦压成字符串，UI 就只会剩下一句「失败」。
 */
enum class FileRejectReason(val wire: String) {
    NoSpace("NoSpace"),
    Denied("Denied"),
    Busy("Busy"),
    TooLarge("TooLarge"),
    Unsupported("Unsupported"),
    ;

    companion object {
        fun fromWire(text: String): FileRejectReason? = entries.firstOrNull { it.wire == text }
    }
}

/** 入站的文件族消息。六条都在这里，接收方向的实现（下一段）直接用 [Chunk] / [Done] / [Offer]。 */
sealed class FileInbound {
    abstract val transferId: String

    data class Offer(
        override val transferId: String,
        val direction: String,
        val name: String,
        val size: Long,
        val sha256: ByteArray,
        val resumeFrom: Long,
    ) : FileInbound() {
        override fun equals(other: Any?): Boolean = this === other ||
            (other is Offer && other.transferId == transferId && other.direction == direction &&
                other.name == name && other.size == size && other.sha256.contentEquals(sha256) &&
                other.resumeFrom == resumeFrom)

        override fun hashCode(): Int = transferId.hashCode()
    }

    data class Accept(
        override val transferId: String,
        val resumeFrom: Long,
        val windowBytes: Long,
    ) : FileInbound()

    data class Reject(
        override val transferId: String,
        val reason: FileRejectReason,
    ) : FileInbound()

    data class Chunk(
        override val transferId: String,
        val offset: Long,
        val data: ByteArray,
        val crc32c: Long,
    ) : FileInbound() {
        override fun equals(other: Any?): Boolean = this === other ||
            (other is Chunk && other.transferId == transferId && other.offset == offset &&
                other.data.contentEquals(data) && other.crc32c == crc32c)

        override fun hashCode(): Int = transferId.hashCode()
    }

    data class Done(
        override val transferId: String,
        val size: Long,
        val sha256: ByteArray,
        val ok: Boolean,
    ) : FileInbound() {
        override fun equals(other: Any?): Boolean = this === other ||
            (other is Done && other.transferId == transferId && other.size == size &&
                other.sha256.contentEquals(sha256) && other.ok == ok)

        override fun hashCode(): Int = transferId.hashCode()
    }

    data class Cancel(
        override val transferId: String,
        val reason: String,
    ) : FileInbound()
}
