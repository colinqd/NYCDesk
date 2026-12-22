package com.nycdesk.app.net

import com.nycdesk.app.protocol.ClipboardMsg

/**
 * 把一份内容切成 `clipboard_data` 序列（纯函数，可单测）。
 *
 * 为什么单独一个对象：分块是**协议事实**（JSON 层单字符串上限 128 KiB），不是界面逻辑；
 * 而它有两处容易写错的地方 —— 文本切点必须落在 UTF-8 字符边界上（否则那一块本身就不是
 * 合法 UTF-8，解析层会直接拒收整条消息），偏移必须首尾相接（对端按它判"有没有丢块"）。
 * 抽出来之后这两条都能被单测直接钉住。
 */
object ClipboardChunker {

    /** null = 超过上限（调用方回 CLIPBOARD_TOO_LARGE，而不是截断发送）。 */
    fun text(request: ClipboardMsg.Get, text: String): List<String>? {
        val total = text.toByteArray(Charsets.UTF_8).size
        if (total > ClipboardMsg.MAX_TEXT_BYTES) return null
        val chunks = ClipboardMsg.chunkText(text)
        var offset = 0L
        return chunks.mapIndexed { index, chunk ->
            val data = ClipboardMsg.data(
                ClipboardMsg.Data(
                    seq = request.seq,
                    format = request.format,
                    offset = offset,
                    total = total.toLong(),
                    isFinal = index == chunks.lastIndex,
                    text = chunk,
                ),
            )
            offset += chunk.toByteArray(Charsets.UTF_8).size
            data
        }
    }

    /** null = 超过上限。 */
    fun bytes(request: ClipboardMsg.Get, bytes: ByteArray): List<String>? {
        if (bytes.size > ClipboardMsg.MAX_IMAGE_BYTES) return null
        val chunks = ClipboardMsg.chunkBytes(bytes)
        var offset = 0L
        return chunks.mapIndexed { index, chunk ->
            val data = ClipboardMsg.data(
                ClipboardMsg.Data(
                    seq = request.seq,
                    format = request.format,
                    offset = offset,
                    total = bytes.size.toLong(),
                    isFinal = index == chunks.lastIndex,
                    bytes = chunk,
                ),
            )
            offset += chunk.size
            data
        }
    }
}
