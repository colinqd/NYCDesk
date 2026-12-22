package com.nycdesk.app.clipboard

import android.content.ContentProvider
import android.content.ContentValues
import android.database.Cursor
import android.net.Uri
import android.os.ParcelFileDescriptor
import java.io.File
import java.io.FileNotFoundException

/**
 * 剪贴板图片的最小 ContentProvider（只读、只服务缓存目录里的 `clipboard-*.png`）。
 *
 * 为什么自己写一个而不是用 `androidx.core.content.FileProvider`：这个 App **没有**任何
 * AndroidX 运行期依赖（`build.gradle.kts` 里只有 testImplementation），为了一个剪贴板
 * 图片把整个 AndroidX Core 拉进来不值得。而 `file://` URI 在 API 24+ 塞进剪贴板会抛
 * `FileUriExposedException` —— 所以必须有一个 content:// 出口。
 *
 * 暴露面刻意压到最小：
 *   * 只读（`openFile` 只接受 "r"）；
 *   * 只服务 `cacheDir` 下文件名匹配 `clipboard-*.png` 的文件 —— 路径穿越（`../`）在
 *     [resolve] 里被挡掉，别的文件一律 `FileNotFoundException`；
 *   * `exported=false` + `grantUriPermissions=true`：只有拿到授权的应用能读。
 */
class ClipboardFileProvider : ContentProvider() {

    override fun onCreate(): Boolean = true

    override fun openFile(uri: Uri, mode: String): ParcelFileDescriptor {
        if (mode != "r") throw FileNotFoundException("clipboard provider is read-only")
        val file = resolve(uri) ?: throw FileNotFoundException("no such clipboard file: $uri")
        return ParcelFileDescriptor.open(file, ParcelFileDescriptor.MODE_READ_ONLY)
    }

    override fun getType(uri: Uri): String = "image/png"

    override fun query(
        uri: Uri,
        projection: Array<out String>?,
        selection: String?,
        selectionArgs: Array<out String>?,
        sortOrder: String?,
    ): Cursor? = null

    override fun insert(uri: Uri, values: ContentValues?): Uri? = null

    override fun delete(uri: Uri, selection: String?, selectionArgs: Array<out String>?): Int = 0

    override fun update(
        uri: Uri,
        values: ContentValues?,
        selection: String?,
        selectionArgs: Array<out String>?,
    ): Int = 0

    private fun resolve(uri: Uri): File? {
        val name = uri.lastPathSegment ?: return null
        // 只认自己写出去的那种名字：路径穿越（`../`）与任意文件读取都在这一条上挡掉。
        if (!name.startsWith("clipboard-") || !name.endsWith(".png")) return null
        if (name.contains('/') || name.contains('\\')) return null
        val dir = context?.cacheDir ?: return null
        val file = File(dir, name)
        return if (file.isFile) file else null
    }

    companion object {
        const val AUTHORITY_SUFFIX = ".clipboard"
    }
}
