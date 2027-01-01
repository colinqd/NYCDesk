package com.nycdesk.app.files

import java.io.File

/**
 * 本机侧的「根」：手机上「去哪里找文件」本身是一个要给用户看的选择。
 *
 * 为什么要这一层（2026-12-16 用户现场：「本机只能显示目录，并且到根目录后没有目录显示」）：
 * 旧版本把**应用专属目录** `Android/data/com.nycdesk.app/files` 当成本机根。那个目录
 * 用户用文件管理器看不见、里面只有本应用自己写的东西，所以列表长期是「一两个空目录」；
 * 从它往上「上一级」会走到 `Android/data` —— Android 11 起这个父目录**不允许应用列举**，
 * `listFiles()` 返回空，界面只能显示「这个目录是空的」，用户读成「到根就没有目录了」。
 *
 * 所以根不是一个目录，而是一张**候选表**：能读的才是可进入的根，读不到的要说清为什么
 * （授权提示由界面按 [FmRoot.readable] 决定），而「上一级」在根上就回这张表，绝不越界。
 */
data class FmRoot(
    val label: String,
    val dir: File,
    val readable: Boolean = false,
    /** 非空 = SAF 授权目录（tree URI）；此时 dir 只是占位，读写走 [FmSafOps]。 */
    val treeUri: String = "",
)

/** 同一个物理目录被两个标签指到（应用目录可能落在某个公开目录下面）时按真实路径去重。 */
fun fmDedupeRoots(roots: List<FmRoot>): List<FmRoot> {
    val seen = HashSet<String>()
    return roots.filter { seen.add(fmRealPath(it.dir)) }
}

/**
 * 位置表的成型：现场探测可读性，并丢掉**不存在**的目录 —— 给一个不存在的文件夹挂
 * 「要授权」的说明是误导（2026-12-18 真机：这台机器没有 Documents，它不是被锁，是从来没有过）。
 * 存在但读不了的保留：那才是授权能解决的。
 */
fun fmUsableRoots(candidates: List<FmRoot>): List<FmRoot> =
    fmDedupeRoots(
        candidates
            .map { it.copy(readable = fmCanList(it.dir)) }
            .filter { it.readable || it.dir.exists() },
    )

fun fmRealPath(dir: File): String = runCatching { dir.canonicalPath }.getOrElse { dir.absolutePath }

/**
 * 能不能列这个目录：**现场试一次**，不看 `Environment.isExternalStorageManager()`。
 *
 * 两者会不一致（逐目录的 scoped storage、某些 ROM 的半授权），而用户看到的就是列表有没有东西；
 * 所以判据取「真的列出了」（返回数组，不是 null/异常）。
 */
fun fmCanList(dir: File): Boolean =
    runCatching { dir.isDirectory && dir.canRead() && dir.list() != null }.getOrDefault(false)

/** 读不到的根要给一句能照着做的原因；能读的显示真实路径。 */
fun fmRootNote(root: FmRoot): String = when {
    root.treeUri.isNotEmpty() -> "SAF 授权目录 · ${fmSafTreeDisplay(root.treeUri)}"
    root.readable -> root.dir.path
    else -> root.dir.path + " · 要「所有文件访问」授权才能列出内容（点它去系统设置）"
}

/** SAF tree URI 的简短显示名（解码 `tree/primary%3ADocuments` 这类末段）。 */
fun fmSafTreeDisplay(treeUri: String): String {
    val marker = treeUri.lastIndexOf("/tree/")
    val raw = if (marker >= 0) treeUri.substring(marker + 6) else treeUri
    val cut = raw.indexOf('/')
    val segment = if (cut >= 0) raw.substring(0, cut) else raw
    return runCatching { java.net.URLDecoder.decode(segment, "UTF-8") }.getOrDefault(segment)
}

/**
 * 从应用外部目录 `/storage/<卷>/Android/data/<包名>/files` 倒推存储卷根（SD 卡/外置卷）。
 * 应用私有目录（/data/...）或不在 Android/data 结构下的路径返回 null。
 */
fun fmVolumeRootOf(appFilesDir: File): File? {
    var current: File? = appFilesDir
    while (current != null) {
        if (current.name == "Android") return current.parentFile
        current = current.parentFile
    }
    return null
}

/**
 * 从 getExternalFilesDirs(null) 推出可移动存储卷的根候选（排除主存储），去重。
 * API < 30 没有 StorageVolume.getDirectory()，靠这条路径拿到 SD 卡根；API 30+ 直接读卷。
 */
fun fmRemovableRootCandidates(primary: File, appExternalFilesDirs: List<File?>): List<FmRoot> {
    val primaryPath = fmRealPath(primary)
    val seen = LinkedHashSet<String>()
    val roots = mutableListOf<FmRoot>()
    for (dir in appExternalFilesDirs) {
        val root = fmVolumeRootOf(dir ?: continue) ?: continue
        val path = fmRealPath(root)
        if (path == primaryPath || !seen.add(path)) continue
        roots.add(FmRoot("存储卡", root))
    }
    return roots
}

/**
 * 「上一级」只在根以内走：返回 null 表示别再往上（已是根、或父目录在根之外）。
 *
 * 越界返回 null 而不是 `dir.parentFile`：父目录在 Android 11+ 多半不可列举，
 * 走上去只会得到一个「空目录」，这正是现场那条症状。到根时的「回位置表」由
 * 界面层在调用前判定（根上是显式的一页，不是一个目录）。
 */
fun fmUpWithin(root: File, dir: File): File? {
    val rootPath = fmRealPath(root)
    val dirPath = fmRealPath(dir)
    if (dirPath == rootPath) return null
    val parent = dir.parentFile ?: return null
    val parentPath = fmRealPath(parent)
    val inside = parentPath == rootPath || parentPath.startsWith(rootPath + File.separator)
    return if (inside) parent else null
}

/** 回「存储位置」页：本机侧的上一级天花板。清选区，列表换画位置表（调用方随后重画）。 */
fun FmPageState.startRootList() {
    side = FmSide.LOCAL
    atRootList = true
    selection = FmSelection()
    fmClearSafState(this)
}

