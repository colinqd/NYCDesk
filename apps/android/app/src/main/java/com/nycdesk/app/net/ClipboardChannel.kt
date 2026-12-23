package com.nycdesk.app.net

import com.nycdesk.app.protocol.ClipboardMsg

/** 本端剪贴板里有什么（只描述，不带内容）。 */
data class LocalClipboard(
    val seq: Long,
    val formats: List<ClipboardMsg.Format>,
    val textBytes: Long = 0,
    val imageWidth: Int = 0,
    val imageHeight: Int = 0,
    val fileCount: Int = 0,
    val sensitive: Boolean = false,
)

/** 一份读出来的内容。三种载荷互斥，按 [format] 选一个。 */
data class ClipboardPayload(
    val format: ClipboardMsg.Format,
    val text: String = "",
    val bytes: ByteArray = ByteArray(0),
    val files: List<String> = emptyList(),
)

/**
 * 本端剪贴板的读写。**平台层实现**（Android 用 ClipboardManager），本文件只定义口径。
 *
 * 为什么 `describe` 与 `read` 分开：延迟渲染的全部意义就是"先只说有什么，用户真要粘贴
 * 时才读内容"。合成一个方法就等于每次复制都把内容读一遍 —— 那正是这个设计要避免的。
 */
interface ClipboardBackend {
    /** 本端剪贴板序号（单调；内容变了它就变）。拿不到时返回 0。 */
    fun sequence(): Long

    /** 现在有什么。空表 = 剪贴板为空（正常状态，不是错误）。 */
    fun describe(): LocalClipboard

    /** 读一份内容。null = 这个格式现在读不到（内容在通知与请求之间变了）。 */
    fun read(format: ClipboardMsg.Format): ClipboardPayload?

    /** 写进本端剪贴板。false = 写不进去（被别的进程占着）。 */
    fun write(payload: ClipboardPayload): Boolean

    /** 释放平台监听器（Android 的剪贴板监听器持有 Activity，不摘就是泄漏）。默认无资源可放。 */
    fun close() {}
}

/**
 * 剪贴板延迟渲染状态机（schema_rev 34）。
 *
 * 与 native `clipboard_channel.cpp` 同一套语义，逐条对齐：
 *   * 只推格式，不推内容；对端要粘贴时才 `clipboard_get`；
 *   * `seq` 是**本端剪贴板的序号**，不是消息序号 —— 它是延迟渲染的一致性凭据：对端拿它
 *     丢弃迟到的旧通知，也拿它声明"我要的是哪一版"；
 *   * 请求的 seq 与当前不符 → `CLIPBOARD_STALE`，**不能**"那就给最新的"：那会把用户以为
 *     自己在粘贴的旧内容换成另一份，而界面上没有任何迹象；
 *   * 分块拼装遇到偏移不连续 → 丢掉整份**并且**回一条失败。只丢不报的话请求方永远等不到
 *     应答，界面上是"已请求、一直在转"。
 *
 * 线程纪律：所有方法都在会话读线程上调用；[onSend] 由实现方转成出站消息。
 */
class ClipboardChannel(
    private val backend: ClipboardBackend?,
    private val onSend: (String) -> Unit,
    private val onAssembled: (ClipboardMsg.Data) -> Unit = {},
) {
    private var seenSeq: Long = 0
    private var lastPollMs: Long = 0

    /**
     * 写本机剪贴板之后，下一次序号变化是不是我们自己写出来的回声。
     *
     * 只在后端**异步**推进序号时置位（写后 `sequence()` 还是旧值）：Android 的
     * `OnPrimaryClipChangedListener` 在主线程异步投递，写后立刻读序号不会变，回调到来时
     * 才前进 —— 那一拍必须吞掉，否则远端内容会被当成「用户新复制」推回对端。
     */
    private var suppressNextChange: Boolean = false

    private var remote: ClipboardMsg.Notice? = null

    private val assembly = Assembly()

    /** 对端最近一次公告（界面据此显示"远端剪贴板：文本 1.2 KB"）。 */
    @Synchronized
    fun remoteNotice(): ClipboardMsg.Notice? = remote

    /**
     * 「粘贴远端剪贴板」：挑一个格式，向对端要那一版的内容。
     *
     * 返回 false = 没有可要的东西（没有远端公告，或公告里一个我们要得起的格式都没有）。
     *
     * 为什么必须带 seq：对端按 seq 判「你手上那份还在不在」，对不上回 `CLIPBOARD_STALE`。
     * 所以**没有公告时不发** —— 发一个 seq=0 的请求只会让用户看到"剪贴板坏了"。
     *
     * 为什么挑格式在这里而不是界面里：远端可能同时有文本和图片（Windows 复制一段带图的
     * 富文本就是），而「粘贴」只能挑一个。挑的顺序是产品决定，散到界面里就会有两份。
     */
    @Synchronized
    fun pasteRemote(): Boolean {
        val notice = remote ?: return false
        val format = REMOTE_FORMAT_ORDER.firstOrNull { it in notice.formats } ?: return false
        onSend(ClipboardMsg.get(ClipboardMsg.Get(seq = notice.seq, format = format)))
        return true
    }

    /**
     * 每拍一次：本端剪贴板变了就推一条通知。
     *
     * 第一次只建立基线 —— 会话刚建立就把用户几小时前复制的东西推过去是错的。
     */
    @Synchronized
    fun poll(nowMs: Long) {
        val local = backend ?: return
        if (lastPollMs != 0L && nowMs >= lastPollMs && nowMs - lastPollMs < POLL_INTERVAL_MS) {
            return
        }
        lastPollMs = nowMs
        val seq = local.sequence()
        if (seenSeq == 0L) {
            seenSeq = seq
            return
        }
        if (seq == seenSeq) return
        seenSeq = seq
        if (suppressNextChange) {
            suppressNextChange = false
            return
        }
        pushLocal()
    }

    /** 把本端剪贴板推给对端（用户显式点"推送"时也走这条）。 */
    @Synchronized
    fun pushLocal(): Boolean {
        val local = backend ?: return false
        val described = local.describe()
        val notice = ClipboardMsg.Notice(
            seq = described.seq,
            formats = described.formats,
            textBytes = described.textBytes,
            imageWidth = described.imageWidth,
            imageHeight = described.imageHeight,
            fileCount = described.fileCount,
            sensitive = described.sensitive,
        )
        onSend(ClipboardMsg.notice(notice))
        return true
    }

    /** 对端的通知。迟到的旧通知直接丢（seq 单调）。 */
    @Synchronized
    fun onNotice(notice: ClipboardMsg.Notice) {
        val current = remote
        if (current != null && notice.seq < current.seq) return
        remote = notice
    }

    /** 对端要某一版的内容。 */
    @Synchronized
    fun onGet(request: ClipboardMsg.Get) {
        val local = backend
        if (local == null) {
            sendError(request, "CLIPBOARD_UNAVAILABLE", "this side has no clipboard backend")
            return
        }
        val current = local.sequence()
        if (request.seq != 0L && current != 0L && request.seq != current) {
            // 不能"那就给最新的"：那会把用户以为自己在粘贴的旧内容换成另一份。
            sendError(request, "CLIPBOARD_STALE", "clipboard changed since the notice")
            return
        }
        val payload = local.read(request.format)
        if (payload == null) {
            sendError(request, "CLIPBOARD_STALE", "clipboard no longer offers this format")
            return
        }
        when (request.format) {
            ClipboardMsg.Format.TEXT -> {
                val chunks = ClipboardChunker.text(request, payload.text)
                if (chunks == null) {
                    sendError(request, "CLIPBOARD_TOO_LARGE", "clipboard text exceeds the limit")
                } else {
                    chunks.forEach(onSend)
                }
            }
            ClipboardMsg.Format.PNG, ClipboardMsg.Format.DIB -> {
                val chunks = ClipboardChunker.bytes(request, payload.bytes)
                if (chunks == null) {
                    sendError(request, "CLIPBOARD_TOO_LARGE", "clipboard image exceeds the limit")
                } else {
                    chunks.forEach(onSend)
                }
            }
            // 文件不分块：路径表本身很小，字节由接收端逐条 file_get 去取。
            ClipboardMsg.Format.FILES -> onSend(
                ClipboardMsg.data(
                    ClipboardMsg.Data(
                        seq = request.seq,
                        format = request.format,
                        offset = 0,
                        total = 0,
                        isFinal = true,
                        files = payload.files,
                    ),
                ),
            )
        }
    }

    /** 对端回来的内容（分块拼装）。 */
    @Synchronized
    fun onData(data: ClipboardMsg.Data) {
        if (data.errorCode.isNotEmpty()) {
            assembly.reset()
            onAssembled(data)
            return
        }
        if (data.format == ClipboardMsg.Format.FILES) {
            assembly.reset()
            onAssembled(
                if (data.files.size > ClipboardMsg.MAX_FILES) {
                    clipboardErrorData(data, "CLIPBOARD_TOO_LARGE", "too many clipboard files")
                } else {
                    data
                },
            )
            return
        }
        // 接收侧必须自己校验上限：发送侧检查只保护「我们发出去」，对端（或 MITM）可以
        // 一直发合法块把 StringBuilder/ByteArrayOutputStream 撑到 OOM（F-08）。
        val error = assembly.accept(data, clipboardLimitFor(data.format))
        if (error != null) {
            assembly.reset()
            onAssembled(error)
            return
        }
        if (!data.isFinal) return
        val assembled = assembly.finish()
        assembly.reset()
        onAssembled(assembled)
    }

    /** 把拼好的内容写进本端剪贴板（用户点"粘贴到本机"时）。 */
    @Synchronized
    fun applyLocal(data: ClipboardMsg.Data): Boolean {
        val local = backend ?: return false
        if (data.errorCode.isNotEmpty()) return false
        if (data.format == ClipboardMsg.Format.FILES) return false
        val before = local.sequence()
        val written = local.write(
            ClipboardPayload(format = data.format, text = data.text, bytes = data.bytes),
        )
        if (written) {
            // 写本机剪贴板会让序号前进。**必须**把它记成"已看过"，否则下一拍 poll 会把
            // 我们自己刚写进去的内容当成"用户复制了新东西"再推回对端 —— 一条无意义的回声。
            val after = local.sequence()
            seenSeq = after
            // 同步推进序号的后端（写后 after != before）已经把这次写入反映在 seenSeq 里；
            // 异步推进的后端（Android 监听回调晚到）写后序号还是旧的，回调到来时会再前进
            // 一次 —— 那一次是回声，必须吞掉。
            suppressNextChange = after == before
        }
        return written
    }

    /** 释放平台监听器（会话结束/重建时调用）。 */
    @Synchronized
    fun close() {
        assembly.reset()
        backend?.close()
    }

    private fun sendError(request: ClipboardMsg.Get, code: String, message: String) {
        onSend(
            ClipboardMsg.data(
                ClipboardMsg.Data(
                    seq = request.seq,
                    format = request.format,
                    offset = 0,
                    total = 0,
                    isFinal = true,
                    errorCode = code,
                    message = message,
                ),
            ),
        )
    }

    private companion object {
        /** 与 native `kClipboardPollIntervalMs` 同值：GetClipboardSequenceNumber 很便宜，但不必每毫秒问一次。 */
        const val POLL_INTERVAL_MS = 200L

        /**
         * 「粘贴」挑格式的顺序。文本在前：它是最常见、也最不会出错的一种（图片要过一遍
         * 解码，DIB 还要看对端能不能转 PNG）。
         */
        val REMOTE_FORMAT_ORDER = listOf(
            ClipboardMsg.Format.TEXT,
            ClipboardMsg.Format.PNG,
            ClipboardMsg.Format.DIB,
        )
    }
}

/**
 * 一份 `clipboard_data` 的分块拼装状态（与 native `ClipboardChannel::Assembly` 同一口径）。
 *
 * 校验全部在这里：`total` 上限、`total` 中途变化、偏移不连续、块越过声明 total / 上限、
 * `is_final` 时没收齐。拆出来是为了让 [ClipboardChannel.onData] 只做分派，不把分支堆成
 * 一个超长函数（detekt LongMethod / CyclomaticComplexMethod）。
 */
private class Assembly {
    private var active = false
    private var seq = 0L
    private var format = ClipboardMsg.Format.TEXT
    private var total = 0L
    private var received = 0L
    private val text = StringBuilder()
    private val bytes = java.io.ByteArrayOutputStream()

    fun reset() {
        active = false
        seq = 0
        format = ClipboardMsg.Format.TEXT
        total = 0
        received = 0
        text.setLength(0)
        bytes.reset()
    }

    /** 校验并接收一块；返回非 null = 这一块出错（调用方 reset 并回给上层）。 */
    fun accept(data: ClipboardMsg.Data, limit: Long): ClipboardMsg.Data? {
        if (data.total < 0 || data.total > limit) {
            return clipboardErrorData(data, "CLIPBOARD_TOO_LARGE", "clipboard data exceeds $limit bytes")
        }
        // seq 或 format 变了：整份丢弃。半份旧内容拼上新的半份，得到的是一份**看起来完整**
        // 的坏数据 —— 图片会显示成花屏，而没有任何一处能校验出来。
        if (active && (seq != data.seq || format != data.format)) reset()
        if (active && total != data.total) {
            return clipboardErrorData(data, "CLIPBOARD_UNAVAILABLE", "clipboard total changed mid-transfer")
        }
        if (!active) {
            active = true
            seq = data.seq
            format = data.format
            total = data.total
            received = 0
        }
        if (data.offset != received) {
            // 偏移不连续：中间丢了一块。丢掉整份**并且**回一条失败 —— 只丢不报的话
            // 请求方永远等不到应答，界面上是"已请求、一直在转"。
            return clipboardErrorData(data, "CLIPBOARD_UNAVAILABLE", "clipboard chunk gap at offset ${data.offset}")
        }
        val chunkBytes = if (data.format == ClipboardMsg.Format.TEXT) {
            data.text.toByteArray(Charsets.UTF_8).size
        } else {
            data.bytes.size
        }
        val end = data.offset + chunkBytes
        if (end > data.total) {
            return clipboardErrorData(data, "CLIPBOARD_UNAVAILABLE", "clipboard chunk beyond declared total")
        }
        if (end > limit) {
            return clipboardErrorData(data, "CLIPBOARD_TOO_LARGE", "clipboard data exceeds $limit bytes")
        }
        if (data.format == ClipboardMsg.Format.TEXT) {
            text.append(data.text)
        } else {
            bytes.write(data.bytes)
        }
        received = end
        return null
    }

    /** 收尾：返回拼好的内容，或「没收齐」的错误。 */
    fun finish(): ClipboardMsg.Data {
        if (received != total) {
            return ClipboardMsg.Data(
                seq = seq,
                format = format,
                offset = 0,
                total = 0,
                isFinal = true,
                errorCode = "CLIPBOARD_UNAVAILABLE",
                message = "clipboard data incomplete",
            )
        }
        return ClipboardMsg.Data(
            seq = seq,
            format = format,
            offset = 0,
            total = total,
            isFinal = true,
            text = if (format == ClipboardMsg.Format.TEXT) text.toString() else "",
            bytes = if (format == ClipboardMsg.Format.TEXT) ByteArray(0) else bytes.toByteArray(),
        )
    }
}

private fun clipboardErrorData(data: ClipboardMsg.Data, code: String, message: String): ClipboardMsg.Data =
    ClipboardMsg.Data(
        seq = data.seq,
        format = data.format,
        offset = 0,
        total = 0,
        isFinal = true,
        errorCode = code,
        message = message,
    )

private fun clipboardLimitFor(format: ClipboardMsg.Format): Long = when (format) {
    ClipboardMsg.Format.TEXT -> ClipboardMsg.MAX_TEXT_BYTES.toLong()
    ClipboardMsg.Format.PNG, ClipboardMsg.Format.DIB -> ClipboardMsg.MAX_IMAGE_BYTES.toLong()
    ClipboardMsg.Format.FILES -> Long.MAX_VALUE
}
