package com.nycdesk.app.protocol

/**
 * 文件管理器（schema_rev 30，NYCD-234）：`session.file_list`(48) 与 `session.file_get`(49)
 * 的构造与解析。`protocol/schema/protocol.toml` 是唯一事实源。
 *
 * 为什么单独一个文件、与 [FileMsg] 分开：文件族那六条都带 `transfer_id`（一次传输的一部分），
 * 这两条不带 —— 它们问的是"远端有什么"和"我要哪一个"。判别顺序与 native
 * `protocol_dispatch.hpp:ClassifyFileBrowseMessage` 逐条对齐：**先看 transfer_id 排除文件族**，
 * 再看 `reply`（应答）、`offset`（下载请求）、`path`（列目录请求）。
 *
 * `reply` 为什么必须存在：会话消息线上是裸 JSON，没有 id/信封；而生成器对**所有**列表恒写出
 * （空目录也写 []），于是列目录的请求与应答逐字节相同 —— 宿主侧实测把请求读成了应答
 * （处理器一次都没被调用）。`reply` 是 required bool、恒写出、取值唯一，两类帧不可能再撞。
 */
object FileBrowseMsg {
    // ---- MsgID（schema [session.file_list] / [session.file_get]；判别不走它们，只用于日志） ----
    const val LIST: Int = 48
    const val GET: Int = 49

    // ---- 错误码（errors.toml rev 30，五条判据是"用户的下一步动作不同"）----
    const val ERR_DENIED: String = "FILE_DENIED"
    const val ERR_NOT_FOUND: String = "FILE_NOT_FOUND"
    const val ERR_ACCESS_DENIED: String = "FILE_ACCESS_DENIED"
    const val ERR_IS_DIRECTORY: String = "FILE_IS_DIRECTORY"
    const val ERR_BUSY: String = "FILE_BUSY"
    const val ERR_NOT_DIRECTORY: String = "FILE_NOT_DIRECTORY"

    /** 根的规范写法：路径一律相对被控端允许的根，`/` 分隔，单点表示根本身。 */
    const val ROOT_PATH: String = "."

    /** 一页里服务端最多给多少项（协议常量 kBrowsePageItems；客户端不按它截断，只用于日志）。 */
    const val PAGE_ITEMS: Int = 200

    data class Entry(val name: String, val size: Long, val isDir: Boolean)

    /** 一次列目录的应答。`errorCode` 为空才是成功（成功时 entries 可能是空表 = 空目录）。 */
    data class ListReply(
        val path: String,
        val root: String,
        val entries: List<Entry>,
        val nextPageToken: String,
        val errorCode: String,
        val message: String,
    ) {
        val ok: Boolean get() = errorCode.isEmpty()
        val hasMore: Boolean get() = nextPageToken.isNotEmpty()
    }

    /** file_get 的失败回包。**成功没有这条消息** —— 那条 file_offer 就是应答。 */
    data class GetFailure(val path: String, val errorCode: String, val message: String)

    sealed class Inbound {
        data class List(val reply: ListReply) : Inbound()
        data class GetFailed(val failure: GetFailure) : Inbound()
    }

    /**
     * 列目录请求。`pageToken` 为空 = 第一页（token 是服务端给的不透明串，客户端只负责带回去）。
     */
    fun listRequest(path: String, pageToken: String = ""): String = Json.stringify(
        Json.obj(
            "path" to path.ifBlank { ROOT_PATH },
            "reply" to false,
            "page_token" to pageToken,
        ),
    )

    /**
     * 取一个文件。[offset] 是**接收端已有**的字节数（0 = 从头）：它同时是断点续传起点与
     * 本消息的判别键（必填 u64，0 也会写出）。
     */
    fun getRequest(path: String, offset: Long = 0L): String = Json.stringify(
        Json.obj(
            "path" to path,
            "offset" to offset.coerceAtLeast(0L),
            "reply" to false,
        ),
    )

    /** 解析一条入站的浏览消息；不是（或不是应答）返回 null。判别顺序照抄 native。 */
    fun parse(text: String): Inbound? {
        if (!text.startsWith("{") || !text.contains("\"reply\"")) return null
        val root = try {
            Json.parse(text) as? Map<*, *> ?: return null
        } catch (_: RuntimeException) {
            return null
        }
        // 只认应答：请求方向我们只发不收（宿主不会来问手机目录）。
        if (root["reply"] as? Boolean != true) return null
        if (root["entries"] != null) {
            val path = root.str("path") ?: return null
            return Inbound.List(
                ListReply(
                    path = path,
                    root = root.str("root") ?: "",
                    entries = parseEntries(root["entries"]),
                    nextPageToken = root.str("page_token") ?: "",
                    errorCode = root.str("error_code") ?: "",
                    message = root.str("message") ?: "",
                ),
            )
        }
        if (root["offset"] == null) return null
        return Inbound.GetFailed(
            GetFailure(
                path = root.str("path") ?: "",
                errorCode = root.str("error_code") ?: "",
                message = root.str("message") ?: "",
            ),
        )
    }

    /**
     * 目录项：坏项跳过而不是让整页失败 —— 一条脏项不该把用户挡在整个目录之外。
     * 缺 name 的行没有身份，跳过；缺 size/is_dir 按 0/false（与服务端默认值同口径）。
     */
    private fun parseEntries(raw: Any?): List<Entry> {
        val list = raw as? List<*> ?: return emptyList()
        val entries = ArrayList<Entry>(list.size)
        for (item in list) {
            val row = item as? Map<*, *> ?: continue
            val name = row.str("name") ?: continue
            entries += Entry(
                name = name,
                size = row.long("size") ?: 0L,
                isDir = row["is_dir"] as? Boolean ?: false,
            )
        }
        return entries
    }

    /** 子项路径：根的子项是名字本身，否则 `当前/名字`（名字里不可能有 '/'，协议只给基名）。 */
    fun childPath(parent: String, name: String): String =
        if (parent.isEmpty() || parent == ROOT_PATH) name else "$parent/$name"

    /** 上一级：根再往上还是根（越界由服务端拒，客户端不自己拼 `..`）。 */
    fun parentPath(path: String): String {
        if (path.isEmpty() || path == ROOT_PATH) return ROOT_PATH
        val cut = path.lastIndexOf('/')
        return if (cut <= 0) ROOT_PATH else path.substring(0, cut)
    }
}
