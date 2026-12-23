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

    private var remote: ClipboardMsg.Notice? = null

    private var assembling = false
    private var assemblySeq: Long = 0
    private var assemblyFormat: ClipboardMsg.Format = ClipboardMsg.Format.TEXT
    private var assemblyTotal: Long = 0
    private var assemblyReceived: Long = 0
    private val assemblyText = StringBuilder()
    private val assemblyBytes = java.io.ByteArrayOutputStream()

    /** 对端最近一次公告（界面据此显示"远端剪贴板：文本 1.2 KB"）。 */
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
        pushLocal()
    }

    /** 把本端剪贴板推给对端（用户显式点"推送"时也走这条）。 */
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
    fun onNotice(notice: ClipboardMsg.Notice) {
        val current = remote
        if (current != null && notice.seq < current.seq) return
        remote = notice
    }

    /** 对端要某一版的内容。 */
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
    fun onData(data: ClipboardMsg.Data) {
        if (data.errorCode.isNotEmpty()) {
            resetAssembly()
            onAssembled(data)
            return
        }
        if (data.format == ClipboardMsg.Format.FILES) {
            resetAssembly()
            onAssembled(data)
            return
        }
        // seq 或 format 变了：整份丢弃。半份旧内容拼上新的半份，得到的是一份**看起来完整**
        // 的坏数据 —— 图片会显示成花屏，而没有任何一处能校验出来。
        if (assembling && (assemblySeq != data.seq || assemblyFormat != data.format)) {
            resetAssembly()
        }
        if (!assembling) {
            assembling = true
            assemblySeq = data.seq
            assemblyFormat = data.format
            assemblyTotal = data.total
            assemblyReceived = 0
        }
        if (data.offset != assemblyReceived) {
            // 偏移不连续：中间丢了一块。丢掉整份**并且**回一条失败 —— 只丢不报的话
            // 请求方永远等不到应答，界面上是"已请求、一直在转"。
            resetAssembly()
            onAssembled(
                ClipboardMsg.Data(
                    seq = data.seq,
                    format = data.format,
                    offset = 0,
                    total = 0,
                    isFinal = true,
                    errorCode = "CLIPBOARD_UNAVAILABLE",
                    message = "clipboard chunk gap at offset ${data.offset}",
                ),
            )
            return
        }
        if (data.format == ClipboardMsg.Format.TEXT) {
            assemblyText.append(data.text)
            assemblyReceived = data.offset + data.text.toByteArray(Charsets.UTF_8).size
        } else {
            assemblyBytes.write(data.bytes)
            assemblyReceived = data.offset + data.bytes.size
        }
        if (!data.isFinal) return
        val assembled = ClipboardMsg.Data(
            seq = assemblySeq,
            format = assemblyFormat,
            offset = 0,
            total = assemblyTotal,
            isFinal = true,
            text = if (assemblyFormat == ClipboardMsg.Format.TEXT) assemblyText.toString() else "",
            bytes = if (assemblyFormat == ClipboardMsg.Format.TEXT) ByteArray(0) else assemblyBytes.toByteArray(),
        )
        resetAssembly()
        onAssembled(assembled)
    }

    /** 把拼好的内容写进本端剪贴板（用户点"粘贴到本机"时）。 */
    fun applyLocal(data: ClipboardMsg.Data): Boolean {
        val local = backend ?: return false
        if (data.errorCode.isNotEmpty()) return false
        if (data.format == ClipboardMsg.Format.FILES) return false
        val written = local.write(
            ClipboardPayload(format = data.format, text = data.text, bytes = data.bytes),
        )
        if (written) {
            // 写本机剪贴板会让序号前进。**必须**把它记成"已看过"，否则下一拍 poll 会把
            // 我们自己刚写进去的内容当成"用户复制了新东西"再推回对端 —— 一条无意义的回声。
            seenSeq = local.sequence()
        }
        return written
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

    private fun resetAssembly() {
        assembling = false
        assemblySeq = 0
        assemblyFormat = ClipboardMsg.Format.TEXT
        assemblyTotal = 0
        assemblyReceived = 0
        assemblyText.setLength(0)
        assemblyBytes.reset()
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
