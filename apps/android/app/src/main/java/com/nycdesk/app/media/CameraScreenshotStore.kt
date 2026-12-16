package com.nycdesk.app.media

import android.content.ContentValues
import android.content.Context
import android.graphics.Bitmap
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.provider.MediaStore
import java.io.File
import java.io.FileOutputStream

/** Saves a bitmap snapshot into Pictures/NYCDesk without requesting broad storage access. */
object CameraScreenshotStore {
    @Suppress("TooGenericExceptionCaught") // 写入失败时必须删除尚未发布的 MediaStore 项。
    fun save(context: Context, bitmap: Bitmap, source: String = "camera"): Uri {
        val app = context.applicationContext
        val sourceTag = when (source) {
            "camera" -> "camera"
            "screen" -> "screen"
            else -> throw IllegalArgumentException("不支持的截图来源")
        }
        val name = "NYCDesk-$sourceTag-${System.currentTimeMillis()}.png"
        if (Build.VERSION.SDK_INT >= 29) {
            val values = ContentValues().apply {
                put(MediaStore.Images.Media.DISPLAY_NAME, name)
                put(MediaStore.Images.Media.MIME_TYPE, "image/png")
                put(MediaStore.Images.Media.RELATIVE_PATH, Environment.DIRECTORY_PICTURES + "/NYCDesk")
                put(MediaStore.Images.Media.IS_PENDING, 1)
            }
            val uri = app.contentResolver.insert(MediaStore.Images.Media.EXTERNAL_CONTENT_URI, values)
                ?: throw IllegalStateException("无法创建截图文件")
            try {
                app.contentResolver.openOutputStream(uri, "w")?.use { output ->
                    check(bitmap.compress(Bitmap.CompressFormat.PNG, 100, output)) { "PNG 编码失败" }
                } ?: throw IllegalStateException("无法写入截图文件")
                app.contentResolver.update(uri, ContentValues().apply {
                    put(MediaStore.Images.Media.IS_PENDING, 0)
                }, null, null)
                return uri
            } catch (error: Throwable) {
                app.contentResolver.delete(uri, null, null)
                throw error
            }
        }
        val directory = File(app.getExternalFilesDir(Environment.DIRECTORY_PICTURES) ?: app.filesDir, "NYCDesk")
        check(directory.exists() || directory.mkdirs()) { "无法创建截图目录" }
        val file = File(directory, name)
        FileOutputStream(file).use { output ->
            check(bitmap.compress(Bitmap.CompressFormat.PNG, 100, output)) { "PNG 编码失败" }
        }
        android.media.MediaScannerConnection.scanFile(app, arrayOf(file.absolutePath), arrayOf("image/png"), null)
        return Uri.fromFile(file)
    }
}
