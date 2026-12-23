package com.nycdesk.app.protocol

/**
 * 文件管理器的写操作（schema_rev 31，NYCD-264）：`file_mkdir`(50) / `file_delete`(51) /
 * `file_move`(52) / `file_rename`(53) / `file_stat`(54) / `file_copy_start`(55) 的请求构造，
 * 以及 `file_copy_progress`(56) / `file_copy_done`(57) 与各应答的解析。
 *
 * 判别顺序与 native `protocol_dispatch.hpp:ClassifyFileOpMessage` 逐条对齐：
 * 每个操作有自己的 required 判别键（`parents` / `recursive+permanent` / `from+to` /
 * `name` / `stats` / `sources` / `current` / `failures`）。**先排除带 `transfer_id` 的文件族**，
 * 因为 `file_offer` 也带 `name`。
 *
 * Android 只做主控：这里只构造请求、只解析应答/进度/结束；宿主侧的请求方向不在手机上处理。
 * 解析器拆在 [FileOpsParser] 里是为了让两个对象各自的可读性都在 detekt 的函数数/复杂度阈值内，
 * 不是为了"分层"——判别顺序仍然只有这一处实现。
 */
object FileOpsMsg {
    const val MKDIR: Int = 50
    const val DELETE: Int = 51
    const val MOVE: Int = 52
    const val RENAME: Int = 53
    const val STAT: Int = 54
    const val COPY_START: Int = 55
    const val COPY_PROGRESS: Int = 56
    const val COPY_DONE: Int = 57

    // 错误码（errors.toml schema_rev 31；判据是用户的下一步动作不同）。
    const val ERR_EXISTS: String = "FILE_EXISTS"
    const val ERR_NOT_FOUND: String = "FILE_NOT_FOUND"
    const val ERR_RECURSIVE_REQUIRED: String = "FILE_RECURSIVE_REQUIRED"
    const val ERR_DISK_FULL: String = "FILE_DISK_FULL"
    const val ERR_IO: String = "FILE_IO_ERROR"

    /** 复制冲突策略（零值 Fail = 绝不覆盖；与 protocol FileConflictPolicy 同序）。 */
    enum class Conflict(val wire: String) {
        FAIL("Fail"),
        OVERWRITE("Overwrite"),
        SKIP("Skip"),
        RENAME("Rename"),
    }

    data class StatEntry(
        val path: String,
        val exists: Boolean,
        val isDir: Boolean,
        val size: Long,
        val mtimeMs: Long,
        val errorCode: String,
    )

    data class Failure(val path: String, val errorCode: String, val message: String)

    data class OpReply(
        val path: String,
        val ok: Boolean,
        val errorCode: String,
        val message: String,
        val permanent: Boolean = false,
        val entriesRemoved: Int = 0,
        val bytesFreed: Long = 0,
        val newPath: String = "",
        val mode: String = "",
    )

    data class StatReply(
        val ok: Boolean,
        val errorCode: String,
        val message: String,
        val stats: List<StatEntry>,
    )

    data class CopyProgress(
        val copyId: String,
        val entriesDone: Int,
        val entriesTotal: Int,
        val bytesDone: Long,
        val bytesTotal: Long,
        val current: String,
        val failed: Int,
    )

    data class CopyDone(
        val copyId: String,
        val ok: Boolean,
        val partial: Boolean,
        val entriesDone: Int,
        val entriesTotal: Int,
        val bytesDone: Long,
        val bytesTotal: Long,
        val failures: List<Failure>,
    )

    sealed class Inbound {
        data class Mkdir(val reply: OpReply) : Inbound()
        data class Delete(val reply: OpReply) : Inbound()
        // move 的应答没有 path 字段（schema 只有 from/to），配对必须靠这两个值。
        data class Move(val reply: OpReply, val from: String, val to: String) : Inbound()
        data class Rename(val reply: OpReply) : Inbound()
        data class Stat(val reply: StatReply) : Inbound()
        data class CopyStarted(val reply: OpReply) : Inbound()
        data class CopyProgressReport(val progress: CopyProgress) : Inbound()
        data class CopyFinished(val done: CopyDone) : Inbound()
    }

    // `ok` 在 native codec（protocol_codec_gen.hpp）里是六条写操作消息的必填 bool——
    // 请求也得带上（宿主 DecodeFile*Ex 对缺键直接 InvalidArgument 静默丢弃，手机只会看到超时）。
    fun mkdirRequest(path: String, parents: Boolean): String = Json.stringify(
        Json.obj("path" to path, "parents" to parents, "reply" to false, "ok" to false),
    )

    fun deleteRequest(path: String, recursive: Boolean): String = Json.stringify(
        Json.obj(
            "path" to path,
            "recursive" to recursive,
            // 这一版宿主直接删、不进回收站；请求里也如实写，避免 UI 以为可以还原。
            "permanent" to true,
            "reply" to false,
            "ok" to false,
        ),
    )

    // mode 在 schema_rev 35 起可省略（宿主忽略请求里的值），但旧宿主（≤ 34）解码器仍要求该键；
    // 客户端过渡期继续写 Rename，新宿主接受带/不带两种形态。
    fun moveRequest(from: String, to: String): String = Json.stringify(
        Json.obj("from" to from, "to" to to, "mode" to "Rename", "reply" to false, "ok" to false),
    )

    fun renameRequest(path: String, name: String): String = Json.stringify(
        Json.obj("path" to path, "name" to name, "reply" to false, "ok" to false),
    )

    fun statRequest(paths: List<String>): String = Json.stringify(
        Json.obj("paths" to paths, "reply" to false, "ok" to false),
    )

    fun copyRequest(
        copyId: String,
        sources: List<String>,
        destDir: String,
        recursive: Boolean,
        conflict: Conflict,
    ): String = Json.stringify(
        Json.obj(
            "copy_id" to copyId,
            "sources" to sources,
            "dest_dir" to destDir,
            "recursive" to recursive,
            "conflict" to conflict.wire,
            "reply" to false,
            "ok" to false,
        ),
    )

    /** 解析一条入站消息；不是本族返回 null。判别顺序与 native 完全一致。 */
    fun parse(text: String): Inbound? {
        if (!text.startsWith("{") || text.contains("\"transfer_id\"")) return null
        val root = try {
            Json.parse(text) as? Map<*, *> ?: return null
        } catch (_: RuntimeException) {
            return null
        }
        FileOpsParser.serverEvent(root)?.let { return it }
        // 以下都是请求/应答共用；只收应答方向。
        if (root["reply"] as? Boolean != true) return null
        return FileOpsParser.reply(root)
    }
}

/** 解析细节：与 [FileOpsMsg] 拆开只为单个类型不越过 detekt 的函数数/复杂度阈值。 */
private object FileOpsParser {
    fun serverEvent(root: Map<*, *>): FileOpsMsg.Inbound? {
        if (root["failures"] != null && root["copy_id"] != null) {
            return FileOpsMsg.Inbound.CopyFinished(copyDone(root))
        }
        if (root["current"] != null && root["copy_id"] != null) {
            return FileOpsMsg.Inbound.CopyProgressReport(copyProgress(root))
        }
        return null
    }

    fun reply(root: Map<*, *>): FileOpsMsg.Inbound? {
        if (root["parents"] != null) {
            return FileOpsMsg.Inbound.Mkdir(opReply(root))
        }
        if (root["recursive"] != null && root["permanent"] != null) {
            return FileOpsMsg.Inbound.Delete(deleteReply(root))
        }
        if (root["from"] != null && root["to"] != null) {
            return FileOpsMsg.Inbound.Move(
                opReply(root).copy(mode = root.str("mode") ?: ""),
                from = root.str("from") ?: "",
                to = root.str("to") ?: "",
            )
        }
        if (root["name"] != null && root["path"] != null) {
            return FileOpsMsg.Inbound.Rename(
                opReply(root).copy(newPath = root.str("new_path") ?: ""),
            )
        }
        if (root["stats"] != null) {
            return FileOpsMsg.Inbound.Stat(statReply(root))
        }
        if (root["sources"] != null && root["copy_id"] != null) {
            return FileOpsMsg.Inbound.CopyStarted(opReply(root))
        }
        return null
    }

    private fun copyDone(root: Map<*, *>): FileOpsMsg.CopyDone {
        val failures = (root["failures"] as? List<*>).orEmpty().mapNotNull { item ->
            val row = item as? Map<*, *> ?: return@mapNotNull null
            FileOpsMsg.Failure(
                path = row.str("path") ?: return@mapNotNull null,
                errorCode = row.str("error_code") ?: "",
                message = row.str("message") ?: "",
            )
        }
        return FileOpsMsg.CopyDone(
            copyId = root.str("copy_id") ?: "",
            ok = root["ok"] as? Boolean ?: false,
            partial = root["partial"] as? Boolean ?: false,
            entriesDone = (root.long("entries_done") ?: 0L).toInt(),
            entriesTotal = (root.long("entries_total") ?: 0L).toInt(),
            bytesDone = root.long("bytes_done") ?: 0L,
            bytesTotal = root.long("bytes_total") ?: 0L,
            failures = failures,
        )
    }

    private fun copyProgress(root: Map<*, *>): FileOpsMsg.CopyProgress = FileOpsMsg.CopyProgress(
        copyId = root.str("copy_id") ?: "",
        entriesDone = (root.long("entries_done") ?: 0L).toInt(),
        entriesTotal = (root.long("entries_total") ?: 0L).toInt(),
        bytesDone = root.long("bytes_done") ?: 0L,
        bytesTotal = root.long("bytes_total") ?: 0L,
        current = root.str("current") ?: "",
        failed = (root.long("failed") ?: 0L).toInt(),
    )

    private fun deleteReply(root: Map<*, *>): FileOpsMsg.OpReply = opReply(root).copy(
        permanent = root["permanent"] as? Boolean ?: true,
        entriesRemoved = (root.long("entries_removed") ?: 0L).toInt(),
        bytesFreed = root.long("bytes_freed") ?: 0L,
    )

    private fun statReply(root: Map<*, *>): FileOpsMsg.StatReply {
        val stats = (root["stats"] as? List<*>).orEmpty().mapNotNull { item ->
            val row = item as? Map<*, *> ?: return@mapNotNull null
            FileOpsMsg.StatEntry(
                path = row.str("path") ?: return@mapNotNull null,
                exists = row["exists"] as? Boolean ?: false,
                isDir = row["is_dir"] as? Boolean ?: false,
                size = row.long("size") ?: 0L,
                mtimeMs = row.long("mtime_ms") ?: 0L,
                errorCode = row.str("error_code") ?: "",
            )
        }
        return FileOpsMsg.StatReply(
            ok = root["ok"] as? Boolean ?: false,
            errorCode = root.str("error_code") ?: "",
            message = root.str("message") ?: "",
            stats = stats,
        )
    }

    private fun opReply(root: Map<*, *>): FileOpsMsg.OpReply = FileOpsMsg.OpReply(
        path = root.str("path") ?: "",
        ok = root["ok"] as? Boolean ?: false,
        errorCode = root.str("error_code") ?: "",
        message = root.str("message") ?: "",
    )
}
