package com.nycdesk.app.protocol

/**
 * 剪贴板三条消息（schema_rev 34，id 65..67）：`protocol/schema/protocol.toml` 的
 * `[session.clipboard]` 起那一段是唯一事实源。
 *
 * 延迟渲染（本族的核心）：`clipboard` 只推「有哪些格式」，**不带内容**；对端真正要粘贴时
 * 才发 `clipboard_get` 拉内容。理由：用户复制一段密码/一张截图，多数时候并不会粘贴到
 * 远端；全量推送等于把每一次 Ctrl+C 都变成一次跨网传输。4K 截图约 8 MB，在会话通道上
 * 会挤占输入/控制消息的队列。
 *
 * 判别键（线上没有 id，只能按键识别，与 native `protocol_dispatch.hpp` 逐条对齐）：
 *   clipboard      —— 带 formats（本族唯一）
 *   clipboard_get  —— 带 seq + format，且不带 text/bytes/files/error_code
 *   clipboard_data —— 带 seq + format，且带 text / bytes / files / error_code 之一
 */
object ClipboardMsg {
    const val CLIPBOARD: Int = 65
    const val CLIPBOARD_GET: Int = 66
    const val CLIPBOARD_DATA: Int = 67

    /**
     * 分块上限 64 KiB（schema 明文）。
     *
     * 它来自 JSON 层的单字符串上限（128 KiB）：base64 之后 64 KiB 变 87384 字符，仍在
     * 上限以内。文本同样分块，切点必须落在 UTF-8 字符边界上 —— 否则那一块本身就不是
     * 合法 UTF-8，解析层会直接拒收整条消息。
     */
    const val CHUNK_BYTES: Int = 64 * 1024

    /** 文本上限（与 native `kClipboardMaxTextBytes` 同值）。 */
    const val MAX_TEXT_BYTES: Int = 1024 * 1024

    /** 图片上限（PNG/DIB 原始编码字节，与 native `kClipboardMaxImageBytes` 同值）。 */
    const val MAX_IMAGE_BYTES: Int = 8 * 1024 * 1024

    /** 文件剪贴板最多几条路径（与 native `kClipboardMaxFiles` 同值）。 */
    const val MAX_FILES: Int = 16

    /** 剪贴板里有什么。零值 [Text] 是最常见也最安全的一侧。 */
    enum class Format(val wire: String) {
        TEXT("Text"),
        PNG("Png"),
        DIB("Dib"),
        FILES("Files"),
    }

    /** 本端剪贴板变了：只推格式，不带内容。 */
    data class Notice(
        val seq: Long,
        val formats: List<Format>,
        val textBytes: Long = 0,
        val imageWidth: Int = 0,
        val imageHeight: Int = 0,
        val fileCount: Int = 0,
        /** 源应用要求"不要同步到别处"（密码管理器）。界面必须显式标出。 */
        val sensitive: Boolean = false,
    )

    /** 请求某一版的内容。 */
    data class Get(val seq: Long, val format: Format)

    /** `clipboard_get` 的应答：一块内容，或一条失败。 */
    data class Data(
        val seq: Long,
        val format: Format,
        val offset: Long,
        val total: Long,
        val isFinal: Boolean,
        val text: String = "",
        val bytes: ByteArray = ByteArray(0),
        val files: List<String> = emptyList(),
        val errorCode: String = "",
        val message: String = "",
    ) {
        // ByteArray 让 data class 的 equals/hashCode 变成引用比较，这里显式实现，
        // 否则"两块内容相等"在单测里永远为 false。
        override fun equals(other: Any?): Boolean {
            if (this === other) return true
            if (other !is Data) return false
            return seq == other.seq && format == other.format && offset == other.offset &&
                total == other.total && isFinal == other.isFinal && text == other.text &&
                bytes.contentEquals(other.bytes) && files == other.files &&
                errorCode == other.errorCode && message == other.message
        }

        override fun hashCode(): Int {
            var result = seq.hashCode()
            result = 31 * result + format.hashCode()
            result = 31 * result + offset.hashCode()
            result = 31 * result + total.hashCode()
            result = 31 * result + isFinal.hashCode()
            result = 31 * result + text.hashCode()
            result = 31 * result + bytes.contentHashCode()
            result = 31 * result + files.hashCode()
            result = 31 * result + errorCode.hashCode()
            result = 31 * result + message.hashCode()
            return result
        }
    }

    fun notice(notice: Notice): String {
        val body = linkedMapOf<String, Any?>(
            "seq" to notice.seq.coerceAtLeast(0L),
            "formats" to notice.formats.map { it.wire },
        )
        // 四个提示字段"有值才写"：空表 + 全零提示是合法的最简形态，写一堆 0 只会让
        // 对端以为"有内容但大小是 0"。
        if (notice.textBytes > 0) body["text_bytes"] = notice.textBytes
        if (notice.imageWidth > 0) body["image_width"] = notice.imageWidth
        if (notice.imageHeight > 0) body["image_height"] = notice.imageHeight
        if (notice.fileCount > 0) body["file_count"] = notice.fileCount
        if (notice.sensitive) body["sensitive"] = true
        return Json.stringify(body)
    }

    fun get(request: Get): String =
        Json.stringify(
            Json.obj(
                "seq" to request.seq.coerceAtLeast(0L),
                "format" to request.format.wire,
            ),
        )

    fun data(data: Data): String {
        val body = linkedMapOf<String, Any?>(
            "seq" to data.seq.coerceAtLeast(0L),
            "format" to data.format.wire,
            "offset" to data.offset.coerceAtLeast(0L),
            "total" to data.total.coerceAtLeast(0L),
            "is_final" to data.isFinal,
        )
        if (data.errorCode.isNotEmpty()) {
            body["error_code"] = data.errorCode
            if (data.message.isNotEmpty()) body["message"] = data.message
        } else {
            when (data.format) {
                Format.TEXT -> body["text"] = data.text
                Format.PNG, Format.DIB -> body["bytes"] = Base64.encode(data.bytes)
                Format.FILES -> body["files"] = data.files
            }
        }
        return Json.stringify(body)
    }

    /** 判别：这条 JSON 是不是本族的哪一条。返回 null = 不是。 */
    fun classify(body: Map<*, *>): Int? {
        if (body.containsKey("formats")) return CLIPBOARD
        if (!body.containsKey("seq") || !body.containsKey("format")) return null
        val hasPayload = body.containsKey("text") || body.containsKey("bytes") ||
            body.containsKey("files") || body.containsKey("error_code")
        return if (hasPayload) CLIPBOARD_DATA else CLIPBOARD_GET
    }

    fun parseNotice(body: Map<*, *>): Notice? {
        val seq = (body["seq"] as? Number)?.toLong() ?: return null
        val raw = body["formats"] as? List<*> ?: return null
        val formats = raw.mapNotNull { item ->
            val name = item as? String ?: return@mapNotNull null
            Format.entries.firstOrNull { it.wire == name }
        }
        return Notice(
            seq = seq,
            formats = formats,
            textBytes = (body["text_bytes"] as? Number)?.toLong() ?: 0L,
            imageWidth = (body["image_width"] as? Number)?.toInt() ?: 0,
            imageHeight = (body["image_height"] as? Number)?.toInt() ?: 0,
            fileCount = (body["file_count"] as? Number)?.toInt() ?: 0,
            sensitive = body["sensitive"] as? Boolean ?: false,
        )
    }

    fun parseGet(body: Map<*, *>): Get? {
        val seq = (body["seq"] as? Number)?.toLong() ?: return null
        val format = parseFormat(body["format"]) ?: return null
        return Get(seq, format)
    }

    fun parseData(body: Map<*, *>): Data? {
        val seq = (body["seq"] as? Number)?.toLong() ?: return null
        val format = parseFormat(body["format"]) ?: return null
        val files = (body["files"] as? List<*>)?.mapNotNull { it as? String } ?: emptyList()
        return Data(
            seq = seq,
            format = format,
            offset = (body["offset"] as? Number)?.toLong() ?: 0L,
            total = (body["total"] as? Number)?.toLong() ?: 0L,
            isFinal = body["is_final"] as? Boolean ?: false,
            text = body["text"] as? String ?: "",
            bytes = (body["bytes"] as? String)?.let { Base64.decode(it) } ?: ByteArray(0),
            files = files,
            errorCode = body["error_code"] as? String ?: "",
            message = body["message"] as? String ?: "",
        )
    }

    private fun parseFormat(value: Any?): Format? {
        val name = value as? String ?: return null
        return Format.entries.firstOrNull { it.wire == name }
    }

    /**
     * 把一段文本切成块，切点落在 UTF-8 字符边界上。
     *
     * 为什么必须对齐：一块以续字节（10xxxxxx）开头的文本本身就不是合法 UTF-8，JSON
     * 解析层会直接拒收整条消息 —— 表现是"大段中文永远传不过去，而英文正常"。
     */
    fun chunkText(text: String): List<String> {
        val bytes = text.toByteArray(Charsets.UTF_8)
        if (bytes.size <= CHUNK_BYTES) return listOf(text)
        val out = ArrayList<String>(bytes.size / CHUNK_BYTES + 1)
        var offset = 0
        while (offset < bytes.size) {
            var end = minOf(offset + CHUNK_BYTES, bytes.size)
            while (end < bytes.size && end > offset && (bytes[end].toInt() and 0xC0) == 0x80) {
                end--
            }
            if (end == offset) end = minOf(offset + CHUNK_BYTES, bytes.size)
            out += String(bytes, offset, end - offset, Charsets.UTF_8)
            offset = end
        }
        return out
    }

    /** 把一段字节切成块（PNG/DIB 没有字符边界问题）。 */
    fun chunkBytes(bytes: ByteArray): List<ByteArray> {
        if (bytes.size <= CHUNK_BYTES) return listOf(bytes)
        val out = ArrayList<ByteArray>(bytes.size / CHUNK_BYTES + 1)
        var offset = 0
        while (offset < bytes.size) {
            val end = minOf(offset + CHUNK_BYTES, bytes.size)
            out += bytes.copyOfRange(offset, end)
            offset = end
        }
        return out
    }
}
