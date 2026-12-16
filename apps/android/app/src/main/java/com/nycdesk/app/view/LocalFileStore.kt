package com.nycdesk.app.view

import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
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

/**
 * 手机本机侧的文件动作（java.io）。
 *
 * 为什么单独一层、且把 `onBytes` / `cancelled` 做成参数：界面的进度与取消必须由**执行侧**
 * 在块之间检查（见 [copy] 的循环），而不是由界面在事后把进度条画到 100%。这一层在
 * JVM 单测里可以直接用真临时目录跑，覆盖「取消时不留半截文件」。
 */
class LocalFileStore {

    fun list(dir: File): List<FsEntry> {
        val files = dir.listFiles() ?: return emptyList()
        return files.map { file ->
            FsEntry(
                name = file.name,
                size = if (file.isDirectory) 0L else file.length(),
                isDir = file.isDirectory,
                modifiedMs = file.lastModified(),
            )
        }
    }

    fun exists(dir: File, name: String): Boolean = File(dir, name).exists()

    fun makeDirectory(dir: File, name: String): File {
        val name0 = validateBaseName(name)
        val target = File(dir, name0)
        if (target.exists()) throw IllegalStateException("这个名字已经存在")
        if (!target.mkdirs()) throw IllegalStateException("系统拒绝创建这个目录")
        return target
    }

    fun rename(file: File, newName: String): File {
        val name0 = validateBaseName(newName)
        val target = File(file.parentFile, name0)
        if (target.exists()) throw IllegalStateException("这个名字已经存在")
        if (!file.renameTo(target)) throw IllegalStateException("系统拒绝改名")
        return target
    }

    private fun validateBaseName(raw: String): String {
        val name = raw.trim()
        if (name.isEmpty()) throw IllegalArgumentException("名字不能为空")
        if (name == "." || name == "..") throw IllegalArgumentException("不能使用 . 或 .. 作为名称")
        if (name.contains('/') || name.contains('\\')) throw IllegalArgumentException("名字里不能带路径分隔符")
        if (name.any { it.isISOControl() }) throw IllegalArgumentException("名字里不能包含控制字符")
        return name
    }

    /** 目录整棵删除。界面已经在确认框里说清「里面的内容一并删掉」。 */
    fun delete(file: File) {
        if (!file.exists()) throw java.io.FileNotFoundException(file.path)
        if (!file.deleteRecursively()) throw IllegalStateException("系统拒绝删除")
    }

    /**
     * 复制一个文件或一整棵目录。目标同名由调用方先按冲突策略处置好。
     *
     * 取消检查放在每个 64 KB 块与每个子项之间：一次复制几百 MB 时，只有块级检查
     * 才能让「取消」在用户点下去后的一瞬间生效，而不是等这一份传完。
     */
    fun copy(
        source: File,
        targetDir: File,
        name: String,
        onBytes: (Long, Long) -> Unit = { _, _ -> },
        cancelled: () -> Boolean = { false },
    ): File {
        val target = File(targetDir, name)
        // 「复制到…」的目标可能由用户选择：同一个文件不能以写方式打开自己，
        // 目录也不能复制进自身子目录；两种情况都必须在执行层拒绝。
        val sourcePath = canonicalOrAbsolute(source)
        val targetPath = canonicalOrAbsolute(target)
        if (targetPath == sourcePath) {
            throw IllegalArgumentException("目标和源是同一个位置：换一个目录，或在冲突里选「重命名」")
        }
        if (source.isDirectory && targetPath.startsWith(sourcePath + File.separator)) {
            throw IllegalArgumentException("不能把目录复制到它自己的子目录里：换一个目录")
        }
        if (!targetDir.isDirectory) throw IllegalArgumentException("目标文件夹不可用")

        // 先写同卷临时副本，完成后再替换目标。这样取消/磁盘满/读写异常都不会截断原目标。
        val staging = File(targetDir, ".nycdesk-copy-${UUID.randomUUID()}")
        try {
            if (source.isDirectory) {
                val total = source.walkTopDown().filter { it.isFile }.sumOf { it.length() }
                copyDirectory(source, staging, CopyRun(total, onBytes, cancelled))
            } else {
                copyFile(source, staging, onBytes, cancelled)
            }
            replaceWithStaged(staging, target)
        } catch (error: Throwable) {
            staging.deleteRecursively()
            throw error
        }
        return target
    }

    /** 已完整写入的 staging 原子替换目标；替换失败时尽力还原旧目标。 */
    private fun replaceWithStaged(staging: File, target: File) {
        val backup = if (target.exists()) {
            File(target.parentFile, ".nycdesk-backup-${UUID.randomUUID()}").also {
                if (!target.renameTo(it)) throw IllegalStateException("无法暂存目标中的旧文件，未覆盖原内容")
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

    private fun canonicalOrAbsolute(file: File): String =
        runCatching { file.canonicalPath }.getOrElse { file.absolutePath }

    private fun copyDirectory(source: File, target: File, run: CopyRun) {
        if (run.cancelled()) throw FmCancelled()
        if (!target.exists() && !target.mkdirs()) throw IllegalStateException("系统拒绝创建目录")
        for (child in source.listFiles().orEmpty()) {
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

    private fun copyFile(
        source: File,
        target: File,
        onBytes: (Long, Long) -> Unit,
        cancelled: () -> Boolean,
    ): Long {
        val total = source.length()
        var done = 0L
        var wasCancelled = false
        val input = FileInputStream(source)
        val output = FileOutputStream(target)
        try {
            val buffer = ByteArray(64 * 1024)
            while (true) {
                if (cancelled()) {
                    wasCancelled = true
                    break
                }
                val read = input.read(buffer)
                if (read <= 0) break
                output.write(buffer, 0, read)
                done += read
                onBytes(done, total)
            }
            output.flush()
        } finally {
            input.close()
            output.close()
        }
        if (wasCancelled) {
            // 半截文件不能留在用户的目录里：取消 = 这一次复制什么都没发生。
            // 删除放在两个流都关掉之后：Windows 上句柄还开着时删不掉。
            target.delete()
            throw FmCancelled()
        }
        return done
    }
}
