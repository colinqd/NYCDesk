package com.nycdesk.app.net

import android.content.ContentResolver
import android.net.Uri
import android.os.ParcelFileDescriptor
import android.provider.OpenableColumns
import java.io.FileInputStream
import java.io.IOException
import java.nio.ByteBuffer
import java.nio.channels.FileChannel

/**
 * SAF（`ACTION_OPEN_DOCUMENT`）选中的文件 —— 文件发送端的源。
 *
 * 为什么走 `openFileDescriptor` 而不是 `File(uri.path)`：SAF 给的是 content:// URI，
 * 真实路径可能是云盘、下载缓存或另一个应用私有目录里的文件，`File.path` 根本没有对应的
 * 可读文件。拿 fd 是唯一被平台保证的方式。
 *
 * 为什么用 `FileChannel` 定位读：断点续传要求"从对端认可的偏移开始读"。`InputStream`
 * 只能从头顺读，100 MB 的续传就变成"先把前面都读一遍再丢掉"。不可定位的 fd（管道）
 * 在这里如实报错，而不是退化成从头重发 —— 从头重发会让对端的 .part 与我们的偏移错位。
 */
class ContentFileSource private constructor(
    private val descriptor: ParcelFileDescriptor,
    override val name: String,
    override val size: Long,
) : FileSource {
    // 必须把 FileInputStream 也留住：只留 FileChannel 时流对象可能被 GC 回收，
    // 而流被 finalize 会关掉 fd —— 传输到一半就变成 SourceBroken（NYCD-360 真机 ~4.5MB 处）。
    private val stream: FileInputStream = FileInputStream(descriptor.fileDescriptor)
    private val channel: FileChannel = stream.channel
    private var position: Long = 0

    @Throws(IOException::class)
    override fun read(offset: Long, want: Int): ByteArray {
        if (want <= 0) return ByteArray(0)
        if (offset != position) {
            try {
                channel.position(offset)
            } catch (e: IOException) {
                throw IOException("源文件不可定位读取，无法从 $offset 续传：${e.message}", e)
            }
            position = offset
        }
        val buffer = ByteBuffer.allocate(want)
        val read = channel.read(buffer)
        if (read <= 0) return ByteArray(0)
        position += read
        return buffer.array().copyOf(read)
    }

    override fun close() {
        try {
            channel.close()
        } catch (_: IOException) {
        }
        try {
            stream.close()
        } catch (_: IOException) {
        }
        try {
            descriptor.close()
        } catch (_: IOException) {
        }
    }

    companion object {
        /**
         * 打开一个 SAF 选中的文件。名字与大小都从 fd 本身取（`fstat`），不从 URI 推断：
         * URI 的文件名可以被对端构造，而这份名字要进 file_offer。
         */
        @Throws(IOException::class)
        fun open(resolver: ContentResolver, uri: Uri): ContentFileSource {
            val descriptor = resolver.openFileDescriptor(uri, "r")
                ?: throw IOException("无法打开所选文件（openFileDescriptor 返回 null）")
            val statSize = try {
                descriptor.statSize
            } catch (_: Exception) {
                -1L
            }
            val size = if (statSize >= 0) statSize else sizeFromColumns(resolver, uri)
            val name = displayName(resolver, uri)
            return ContentFileSource(descriptor, name, size)
        }

        private fun sizeFromColumns(resolver: ContentResolver, uri: Uri): Long {
            val projection = arrayOf(OpenableColumns.SIZE)
            resolver.query(uri, projection, null, null, null)?.use { cursor ->
                if (cursor.moveToFirst()) {
                    val index = cursor.getColumnIndex(OpenableColumns.SIZE)
                    if (index >= 0 && !cursor.isNull(index)) return cursor.getLong(index)
                }
            }
            throw IOException("无法确定所选文件的大小")
        }

        private fun displayName(resolver: ContentResolver, uri: Uri): String {
            val projection = arrayOf(OpenableColumns.DISPLAY_NAME)
            resolver.query(uri, projection, null, null, null)?.use { cursor ->
                if (cursor.moveToFirst()) {
                    val index = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME)
                    if (index >= 0 && !cursor.isNull(index)) {
                        val text = cursor.getString(index)
                        if (!text.isNullOrBlank()) return text
                    }
                }
            }
            // 没有 DISPLAY_NAME 的提供方是合法的（协议要求的是基名，这里退到 URI 的最后一段）。
            return uri.lastPathSegment?.substringAfterLast('/')?.takeIf { it.isNotBlank() } ?: "file"
        }
    }
}
