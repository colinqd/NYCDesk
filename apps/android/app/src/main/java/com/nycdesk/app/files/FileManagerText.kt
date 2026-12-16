package com.nycdesk.app.files

import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * 文件管理页的文案与错误翻译（纯 JVM，可单测）。
 *
 * 单列一个文件而不是塞进模型：detekt 对「一个文件里的顶层函数数」有上限（11），
 * 而这一层天然是一组互不依赖的小函数。分开之后模型与文案各自都能再加东西。
 */

/** 目录没有「大小」这个事实，显示 `—`；画成 0 B 会让人以为它是空文件。 */
fun fmSizeLabel(entry: FsEntry): String = if (entry.isDir) "—" else fmFormatSize(entry.size)

fun fmFormatSize(bytes: Long): String = when {
    bytes < 1024 -> "$bytes B"
    bytes < 1024L * 1024 -> String.format(Locale.US, "%.1f KB", bytes / 1024.0)
    bytes < 1024L * 1024 * 1024 -> String.format(Locale.US, "%.1f MB", bytes / (1024.0 * 1024))
    else -> String.format(Locale.US, "%.2f GB", bytes / (1024.0 * 1024 * 1024))
}

fun fmTypeLabel(entry: FsEntry): String = if (entry.isDir) "文件夹" else fmFileType(entry.name)

fun fmFileType(name: String): String {
    val dot = name.lastIndexOf('.')
    if (dot <= 0 || dot == name.length - 1) return "文件"
    return name.substring(dot + 1).uppercase(Locale.US) + " 文件"
}

fun fmModifiedLabel(modifiedMs: Long): String {
    if (modifiedMs <= 0L) return "—"
    return SimpleDateFormat("yyyy-MM-dd HH:mm", Locale.US).format(Date(modifiedMs))
}

/**
 * 错误 → 一句人话。认得的才给具体原因，其余保留原文：
 * 「一句 file_denied 帮不了任何人」是本产品对失败文案的底线。
 */
fun fmDescribeError(error: Throwable): String = when (error) {
    is SecurityException -> "没有权限：这个位置被系统保护"
    is java.io.FileNotFoundException -> "文件或目录已经不存在（可能已被移动或删除）"
    is java.io.IOException -> {
        val text = error.message.orEmpty()
        when {
            text.contains("ENOSPC", ignoreCase = true) || text.contains("space", ignoreCase = true) ->
                "磁盘空间不足"
            text.contains("EACCES", ignoreCase = true) || text.contains("denied", ignoreCase = true) ->
                "没有权限：这个位置被系统保护"
            text.isEmpty() -> "操作失败（系统未给出原因）"
            else -> text
        }
    }
    else -> error.message?.takeIf { it.isNotEmpty() } ?: "操作失败（未给出原因）"
}

/** 被控端协议错误码 → 下一步动作（与桌面端同一套口径，含契约 rev 31 新增的四条）。 */
fun fmDescribeRemoteError(code: String, detail: String = ""): String = when (code) {
    "FILE_DENIED" -> "被控端没有开启文件通道：请到被控端的「被控端」页确认「允许文件传输」是开的"
    "FILE_ACCESS_DENIED" -> "被控端只允许访问它自己的用户目录，当前路径在外面 —— 用「上一级」回到根目录再试"
    "FILE_NOT_FOUND" -> "被控端上已经没有这个文件（可能被移动或删除），刷新一下再看"
    "FILE_IS_DIRECTORY" -> "这是一个目录，要下载它请先进入目录、逐项选择"
    "FILE_NOT_DIRECTORY" -> "目标不是一个目录，被控端拒绝了这次列表请求"
    "FILE_BUSY" -> "被控端正在传另一个文件，等它结束再试"
    "FILE_EXISTS" -> "目标里已经有同名项目：换一个名字、选覆盖，或先删掉目标"
    "FILE_RECURSIVE_REQUIRED" -> "这是一个目录：删除/复制要确认「含子项」"
    "FILE_DISK_FULL" -> "被控端磁盘空间不足：清理对方的磁盘再试"
    "FILE_IO_ERROR" -> "被控端磁盘写失败了（多为介质问题或跨卷删源失败），看下面的原文"
    else -> if (detail.isNotEmpty()) "$detail（$code）" else "被控端拒绝了这次操作（$code）"
}


/** 规范路径比较，避免符号链接和相对路径造成目录边界判断绕过。 */
fun fmCanonicalPath(file: File): String =
    runCatching { file.canonicalPath }.getOrElse { file.absolutePath }
