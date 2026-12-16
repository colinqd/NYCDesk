package com.nycdesk.app.files

import java.io.File
import java.io.FileInputStream
import java.io.FileNotFoundException
import java.io.FileOutputStream
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream
import java.util.UUID

class FmCancelled : Exception("已取消")

/** 一次复制的总进度：目录复制时所有文件共用同一个计数器，进度才不会来回跳。 */
private class CopyRun(
    val total: Long,
    val onBytes: (Long, Long) -> Unit,
    val cancelled: () -> Boolean,
) {
    var done: Long = 0L
}

private fun validateFmBaseName(raw: String): String {
    val name = raw.trim()
    require(name.isNotEmpty()) { "名字不能为空" }
    require(name != "." && name != "..") { "不能使用 . 或 .. 作为名称" }
    require(!name.contains('/') && !name.contains('\\')) { "名字里不能带路径分隔符" }
    require(name.none { it.isISOControl() }) { "名字里不能包含控制字符" }
    return name
}

private fun canonicalOrAbsolute(file: File): String =
    runCatching { file.canonicalPath }.getOrElse { file.absolutePath }

/**
 * 与 Android UI 无关的本机文件存储层。
 * 复制先写同目录 staging 文件，完整成功后才替换目标；取消或失败不会截断原目标。
 */
class LocalFileStore {

    fun list(dir: File): List<FsEntry> {
        if (!dir.exists()) throw FileNotFoundException(dir.path)
        if (!dir.isDirectory) throw IOException("不是文件夹：${dir.path}")
        val files = dir.listFiles() ?: throw IOException("无法读取文件夹内容：${dir.path}")
        return files.map { file ->
            FsEntry(
                name = file.name,
                size = if (file.isDirectory) 0L else file.length(),
                isDir = file.isDirectory,
                modifiedMs = file.lastModified(),
            )
        }
    }

    fun exists(dir: File, name: String): Boolean = File(dir, validateFmBaseName(name)).exists()

    fun makeDirectory(dir: File, name: String): File {
        require(dir.isDirectory) { "目标文件夹不可用" }
        val target = File(dir, validateFmBaseName(name))
        if (target.exists()) throw IllegalStateException("这个名字已经存在")
        if (!target.mkdirs()) throw IllegalStateException("系统拒绝创建这个目录")
        return target
    }

    fun rename(file: File, newName: String): File {
        if (!file.exists()) throw FileNotFoundException(file.path)
        val target = File(file.parentFile, validateFmBaseName(newName))
        if (target.exists()) throw IllegalStateException("这个名字已经存在")
        if (!file.renameTo(target)) throw IllegalStateException("系统拒绝改名")
        return target
    }

    /** 目录整棵删除；调用方负责在 UI 上明确告知这是永久删除。 */
    fun delete(file: File) {
        if (!file.exists()) throw FileNotFoundException(file.path)
        if (!file.deleteRecursively()) throw IllegalStateException("系统拒绝删除")
    }

    /**
     * 复制一个文件或一整棵目录。目标同名由调用方按冲突策略处置。
     * 取消检查在每个 64 KB 块与每个子项之间，避免大文件复制时按钮长时间无响应。
     */
    fun copy(
        source: File,
        targetDir: File,
        name: String,
        onBytes: (Long, Long) -> Unit = { _, _ -> },
        cancelled: () -> Boolean = { false },
    ): File {
        if (!source.exists()) throw FileNotFoundException(source.path)
        require(targetDir.isDirectory) { "目标文件夹不可用" }
        val target = File(targetDir, validateFmBaseName(name))
        if (target.exists() && target.isDirectory != source.isDirectory) {
            throw IllegalArgumentException("同名目标与源文件类型不同，不能直接覆盖；请改名或先移除目标")
        }
        val sourcePath = canonicalOrAbsolute(source)
        val targetPath = canonicalOrAbsolute(target)
        require(targetPath != sourcePath) {
            "目标和源是同一个位置：换一个目录，或在冲突里选「重命名」"
        }
        require(!source.isDirectory || !targetPath.startsWith(sourcePath + File.separator)) {
            "不能把目录复制到它自己的子目录里：换一个目录"
        }

        val staging = File(targetDir, ".nycdesk-copy-${UUID.randomUUID()}")
        var committed = false
        try {
            if (source.isDirectory) {
                val total = source.walkTopDown().filter { it.isFile }.sumOf { it.length() }
                copyDirectory(source, staging, CopyRun(total, onBytes, cancelled))
            } else {
                copyFile(source, staging, onBytes, cancelled)
            }
            replaceWithStaged(staging, target)
            committed = true
            return target
        } finally {
            if (!committed) staging.deleteRecursively()
        }
    }

    /** 已完整写入 staging 后再替换目标；替换失败时尽力还原旧目标。 */
    private fun replaceWithStaged(staging: File, target: File) {
        val backup = if (target.exists()) {
            File(target.parentFile, ".nycdesk-backup-${UUID.randomUUID()}").also {
                if (!target.renameTo(it)) {
                    throw IllegalStateException("无法暂存目标中的旧文件，未覆盖原内容")
                }
            }
        } else {
            null
        }
        if (!staging.renameTo(target)) {
            val restored = backup?.renameTo(target) ?: (backup == null)
            if (!restored) {
                throw IllegalStateException("新文件写入完成，但替换失败；原文件备份保留在 ${backup?.name}")
            }
            throw IllegalStateException("复制已完成，但系统拒绝替换目标文件")
        }
        if (backup != null && !backup.deleteRecursively()) {
            throw IllegalStateException("新文件已替换，但旧副本未能清理：${backup.name}")
        }
    }

    private fun copyDirectory(source: File, target: File, run: CopyRun) {
        if (run.cancelled()) throw FmCancelled()
        if (!target.exists() && !target.mkdirs()) throw IllegalStateException("系统拒绝创建目录")
        val children = source.listFiles() ?: throw IOException("无法读取源文件夹：${source.path}")
        for (child in children) {
            if (run.cancelled()) throw FmCancelled()
            if (child.isDirectory) {
                copyDirectory(child, File(target, child.name), run)
            } else {
                val offset = run.done
                copyFile(
                    child,
                    File(target, child.name),
                    { copied, _ ->
                        run.done = offset + copied
                        run.onBytes(run.done, run.total)
                    },
                    run.cancelled,
                )
            }
        }
    }

    private data class CopyResult(val bytesCopied: Long, val cancelled: Boolean)

    private fun copyFile(
        source: File,
        target: File,
        onBytes: (Long, Long) -> Unit,
        cancelled: () -> Boolean,
    ): Long {
        val total = source.length()
        val result = FileInputStream(source).use { input ->
            FileOutputStream(target).use { output ->
                copyStream(input, output, total, onBytes, cancelled)
            }
        }
        if (result.cancelled) {
            // 两个流关闭后再删除临时文件，避免文件句柄仍开着时删除失败。
            target.delete()
            throw FmCancelled()
        }
        return result.bytesCopied
    }

    private fun copyStream(
        input: InputStream,
        output: OutputStream,
        total: Long,
        onBytes: (Long, Long) -> Unit,
        cancelled: () -> Boolean,
    ): CopyResult {
        val buffer = ByteArray(64 * 1024)
        var done = 0L
        while (true) {
            if (cancelled()) return CopyResult(done, cancelled = true)
            val read = input.read(buffer)
            if (read < 0) break
            if (read == 0) continue
            output.write(buffer, 0, read)
            done += read
            onBytes(done, total)
        }
        output.flush()
        return CopyResult(done, cancelled = false)
    }
}
