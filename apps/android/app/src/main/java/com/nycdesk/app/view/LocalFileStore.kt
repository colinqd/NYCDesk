package com.nycdesk.app.view

import com.nycdesk.app.files.FsEntry

import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream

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
        val name0 = name.trim()
        if (name0.isEmpty()) throw IllegalArgumentException("名字不能为空")
        val target = File(dir, name0)
        if (target.exists()) throw IllegalStateException("这个名字已经存在")
        if (!target.mkdirs()) throw IllegalStateException("系统拒绝创建这个目录")
        return target
    }

    fun rename(file: File, newName: String): File {
        val name0 = newName.trim()
        if (name0.isEmpty()) throw IllegalArgumentException("名字不能为空")
        if (name0.contains('/')) throw IllegalArgumentException("名字里不能带路径分隔符")
        val target = File(file.parentFile, name0)
        if (target.exists()) throw IllegalStateException("这个名字已经存在")
        if (!file.renameTo(target)) throw IllegalStateException("系统拒绝改名")
        return target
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
        // 「复制到…」的目标是用户手打的路径，默认值就是**当前目录** —— 撞上同名时再选「覆盖」，
        // 就成了「同一个文件以写方式打开自己」：FileOutputStream 先截断，随后读到 EOF，
        // 用户的文件变 0 字节。目标落在源目录里面则会在遍历途中不断长出新内容。
        // 这两种都必须在这里拒绝，不能靠界面的默认值挡。
        val sourcePath = canonicalOrAbsolute(source)
        val targetPath = canonicalOrAbsolute(target)
        if (targetPath == sourcePath) {
            throw IllegalArgumentException("目标和源是同一个位置：换一个目录，或在冲突里选「重命名」")
        }
        if (source.isDirectory && targetPath.startsWith(sourcePath + File.separator)) {
            throw IllegalArgumentException("不能把目录复制到它自己的子目录里：换一个目录")
        }
        if (source.isDirectory) {
            val total = source.walkTopDown().filter { it.isFile }.sumOf { it.length() }
            copyDirectory(source, target, CopyRun(total, onBytes, cancelled))
        } else {
            copyFile(source, target, onBytes, cancelled)
        }
        return target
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
