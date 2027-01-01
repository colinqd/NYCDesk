package com.nycdesk.app.files

import android.app.Activity
import android.content.ActivityNotFoundException
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.os.storage.StorageManager
import android.widget.Toast
import java.io.File

/**
 * 手机侧存储位置的发现与 SAF 授权入口（NYCD-512）。
 *
 * 位置表要覆盖权限范围内所有存储位置：内部共享存储 + 可移动存储卷（SD 卡/OTG）+ SAF
 * 授权目录。放这里而不是 PageController 里，是为了不把页面的函数数顶过 detekt 阈值。
 */

/** 可移动存储卷（SD 卡/OTG）：API 30+ 读 StorageVolume.directory，旧系统从应用外部目录倒推。 */
fun fmRemovableRoots(context: Context, primary: File): List<FmRoot> {
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
        val manager = context.getSystemService(StorageManager::class.java) ?: return emptyList()
        val primaryPath = fmRealPath(primary)
        return manager.storageVolumes.mapNotNull { volume ->
            if (volume.state != Environment.MEDIA_MOUNTED) return@mapNotNull null
            val dir = volume.directory ?: return@mapNotNull null
            if (volume.isPrimary || fmRealPath(dir) == primaryPath) return@mapNotNull null
            val label = runCatching { volume.getDescription(context) }.getOrNull()
                ?.takeIf { it.isNotBlank() } ?: "存储卡"
            FmRoot(label, dir)
        }
    }
    return fmRemovableRootCandidates(primary, context.getExternalFilesDirs(null)?.toList() ?: emptyList())
}

/** 位置表刷新可读性：SAF 根是 content:// 命名空间，不能用占位 File 调 fmCanList 判成不可读。 */
fun fmRefreshRootReadability(roots: List<FmRoot>): List<FmRoot> =
    roots.map { root ->
        if (root.treeUri.isNotEmpty()) root else root.copy(readable = fmCanList(root.dir))
    }

/** 「授权目录」：打开系统 SAF 目录选择器。 */
fun fmPickSafTree(context: Context, requestCode: Int) {
    val intent = Intent(Intent.ACTION_OPEN_DOCUMENT_TREE).apply {
        addFlags(
            Intent.FLAG_GRANT_READ_URI_PERMISSION or
                Intent.FLAG_GRANT_WRITE_URI_PERMISSION or
                Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION,
        )
    }
    val activity = context as? Activity
    if (activity == null) {
        Toast.makeText(context, "当前页面不能打开系统目录选择器", Toast.LENGTH_LONG).show()
        return
    }
    try {
        activity.startActivityForResult(intent, requestCode)
    } catch (e: ActivityNotFoundException) {
        Toast.makeText(context, "这台系统没有目录选择器：${e.message ?: "无入口"}", Toast.LENGTH_LONG).show()
    }
}

/** 持久化 SAF 目录的读/写授权；返回 false = 系统没有给长期权限。 */
fun fmPersistSafTree(context: Context, uri: Uri): Boolean {
    val readWrite = Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION
    return runCatching {
        context.contentResolver.takePersistableUriPermission(uri, readWrite)
    }.isSuccess || runCatching {
        context.contentResolver.takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION)
    }.isSuccess
}

/** SAF 目录授权回来后的收口：持久化授权 + 重算位置表 + 切回位置页并提示。 */
fun fmOnSafTreePicked(controller: FileManagerPageController, context: Context, uri: Uri) {
    val persisted = fmPersistSafTree(context, uri)
    controller.onRootsChanged(revealRoots = true)
    val message = if (persisted) {
        "已添加授权目录：${fmSafTreeDisplay(uri.toString())}"
    } else {
        "系统没有授予长期访问权限：这个目录可能只在本次有效"
    }
    Toast.makeText(context, message, Toast.LENGTH_LONG).show()
}
