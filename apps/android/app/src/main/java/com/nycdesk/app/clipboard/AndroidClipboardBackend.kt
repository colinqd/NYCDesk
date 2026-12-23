package com.nycdesk.app.clipboard

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.net.Uri
import com.nycdesk.app.net.ClipboardBackend
import com.nycdesk.app.net.ClipboardPayload
import com.nycdesk.app.net.LocalClipboard
import com.nycdesk.app.protocol.ClipboardMsg
import java.io.File

/**
 * Android 剪贴板后端（平台层：只调 OS API，不含协议逻辑）。
 *
 * 与 Windows 后端的差别，逐条说明为什么：
 *   * **没有序号**：Android 没有 `GetClipboardSequenceNumber`。这里用
 *     `OnPrimaryClipChangedListener` 自己数一个单调计数 —— 它只在**本进程活着**时计数，
 *     所以进程刚起来时基线是 0，第一次 poll 只建立基线（与 native 同一条纪律：会话刚建立
 *     就把用户几小时前复制的东西推过去是错的）。
 *   * **图片只能走 URI**：`ClipData` 的图片项是一个 `content://` URI，不是字节。读的时候
 *     顺着 URI 读；写的时候先落到应用缓存目录，再用 FileProvider 包成 URI —— 直接把
 *     `file://` 塞进剪贴板在 API 24+ 会抛 `FileUriExposedException`。
 *   * **敏感标记拿不到**：Android 没有 `CanIncludeInClipboardHistory` 的公开 API，
 *     所以 `sensitive` 恒为 false。这是**如实降级**：宁可少标一次，也不假装标了。
 */
class AndroidClipboardBackend(private val context: Context) : ClipboardBackend {

    private val manager = context.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
    private val lock = Any()

    @Volatile private var counter: Long = 0
    @Volatile private var closed = false

    /**
     * 我们自己刚写了几次剪贴板：对应的监听回调是回声，不许再让序号前进。
     *
     * 为什么需要：`setPrimaryClip` 触发的 `OnPrimaryClipChangedListener` 在主线程异步投递，
     * 写后立刻读 `sequence()` 还是旧值；如果回调再 `counter += 1`，下一拍 poll 就会把
     * 远端内容当成「用户新复制」推回对端。所以 write 同步推进计数器，并吞掉这次回调。
     * 用计数而不是布尔：连续两次写入的回调可能都还没到，布尔只能吞掉第一个。
     */
    private var selfWritesPending = 0

    private val listener = ClipboardManager.OnPrimaryClipChangedListener {
        synchronized(lock) {
            when {
                closed -> Unit
                selfWritesPending > 0 -> selfWritesPending -= 1
                else -> counter += 1
            }
        }
    }

    init {
        manager.addPrimaryClipChangedListener(listener)
    }

    override fun sequence(): Long = counter

    /** 摘掉系统监听器：它持有本对象（进而持有 Activity），不摘就是每场会话泄漏一个。 */
    override fun close() {
        if (closed) return
        closed = true
        runCatching { manager.removePrimaryClipChangedListener(listener) }
    }

    override fun describe(): LocalClipboard {
        if (closed) return LocalClipboard(seq = counter, formats = emptyList())
        val clip = manager.primaryClip
        if (clip == null || clip.itemCount == 0) {
            return LocalClipboard(seq = counter, formats = emptyList())
        }
        val formats = LinkedHashSet<ClipboardMsg.Format>()
        var textBytes = 0L
        var imageWidth = 0
        var imageHeight = 0
        for (index in 0 until clip.itemCount) {
            val item = clip.getItemAt(index)
            val uri = item.uri
            if (uri != null && isImage(uri)) {
                formats += ClipboardMsg.Format.PNG
                val size = imageSize(uri)
                if (size != null) {
                    imageWidth = size.first
                    imageHeight = size.second
                }
            } else {
                val text = item.coerceToText(context)?.toString().orEmpty()
                if (text.isNotEmpty()) {
                    formats += ClipboardMsg.Format.TEXT
                    textBytes += text.toByteArray(Charsets.UTF_8).size
                }
            }
        }
        return LocalClipboard(
            seq = counter,
            formats = formats.toList(),
            textBytes = textBytes,
            imageWidth = imageWidth,
            imageHeight = imageHeight,
        )
    }

    override fun read(format: ClipboardMsg.Format): ClipboardPayload? {
        if (closed) return null
        val clip = manager.primaryClip ?: return null
        if (clip.itemCount == 0) return null
        val item = clip.getItemAt(0)
        return when (format) {
            ClipboardMsg.Format.TEXT -> {
                val text = item.coerceToText(context)?.toString().orEmpty()
                if (text.isEmpty()) null else ClipboardPayload(ClipboardMsg.Format.TEXT, text = text)
            }
            ClipboardMsg.Format.PNG, ClipboardMsg.Format.DIB -> {
                val uri = item.uri ?: return null
                val bytes = try {
                    context.contentResolver.openInputStream(uri)?.use { it.readBytes() }
                } catch (_: java.io.IOException) {
                    null
                } ?: return null
                ClipboardPayload(ClipboardMsg.Format.PNG, bytes = bytes)
            }
            // 文件剪贴板在 Android 上是"多个 content URI"，而协议要的是**浏览根相对路径**
            // —— 那是被控端的路径空间，本端给不出来。如实不支持，而不是编一份假路径。
            ClipboardMsg.Format.FILES -> null
        }
    }

    override fun write(payload: ClipboardPayload): Boolean {
        if (closed) return false
        synchronized(lock) { selfWritesPending += 1 }
        val ok = try {
            when (payload.format) {
                ClipboardMsg.Format.TEXT -> {
                    manager.setPrimaryClip(ClipData.newPlainText("NYCDesk", payload.text))
                    true
                }
                ClipboardMsg.Format.PNG, ClipboardMsg.Format.DIB -> {
                    val file = File(context.cacheDir, "clipboard-${System.currentTimeMillis()}.png")
                    file.writeBytes(payload.bytes)
                    // 自建 provider（见 ClipboardFileProvider）：本 App 没有 AndroidX 运行期依赖，
                    // 而 file:// URI 在 API 24+ 塞进剪贴板会抛 FileUriExposedException。
                    val uri = Uri.parse(
                        "content://${context.packageName}${ClipboardFileProvider.AUTHORITY_SUFFIX}/${file.name}",
                    )
                    manager.setPrimaryClip(ClipData.newUri(context.contentResolver, "NYCDesk", uri))
                    true
                }
                ClipboardMsg.Format.FILES -> false
            }
        } catch (_: RuntimeException) {
            // 剪贴板被别的进程占着（Android 上少见但存在）：如实失败，让界面说"稍后重试"。
            false
        }
        if (!ok) {
            synchronized(lock) { selfWritesPending = (selfWritesPending - 1).coerceAtLeast(0) }
            return false
        }
        // 同步推进：applyLocal 紧接着读 sequence() 就能拿到新值，不会把这次写入当成旧序号。
        synchronized(lock) { counter += 1 }
        return true
    }

    private fun isImage(uri: Uri): Boolean {
        val type = context.contentResolver.getType(uri) ?: return false
        return type.startsWith("image/")
    }

    private fun imageSize(uri: Uri): Pair<Int, Int>? = try {
        val options = android.graphics.BitmapFactory.Options().apply { inJustDecodeBounds = true }
        context.contentResolver.openInputStream(uri)?.use {
            android.graphics.BitmapFactory.decodeStream(it, null, options)
        }
        if (options.outWidth > 0) options.outWidth to options.outHeight else null
    } catch (_: java.io.IOException) {
        null
    }
}
