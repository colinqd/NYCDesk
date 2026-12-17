package com.nycdesk.app.files

/**
 * 文件管理页的纯逻辑：目录项、排序、多选、冲突、批量进度、路径与面包屑。
 *
 * 与 View 分开的理由：这一层在 JVM 单测里能直接跑（不需要 Robolectric），而
 * 「目录在前」「Shift 连选按屏幕顺序」「N/M 完成」这些判据全部在这一层 ——
 * 界面只负责把它们画出来。放在 View 里测，一条用例要摆一整棵树。
 *
 * 文案（大小/类型/时间/错误）在 FileManagerText.kt：那一组是互不依赖的小函数，
 * 单列出来是为了让两个文件各自的顶层函数数都在 detekt 的上限之内。
 */

data class FsEntry(
    val name: String,
    val size: Long,
    val isDir: Boolean,
    val modifiedMs: Long = 0L,
)

enum class FmSortKey { NAME, SIZE, MODIFIED, TYPE }

data class FmSort(val key: FmSortKey = FmSortKey.NAME, val ascending: Boolean = true) {
    /** 同一列切升降，换一列从升序开始（资源管理器口径）。 */
    fun toggled(next: FmSortKey): FmSort =
        if (next == key) copy(ascending = !ascending) else FmSort(next, true)
}

fun fmCompareNames(a: String, b: String): Int {
    val result = a.compareTo(b, ignoreCase = true)
    return if (result != 0) result else a.compareTo(b)
}

/**
 * 目录恒在前，组内按 [sort] 排；方向只作用于主键，平手时按名字升序。
 *
 * 降序也不许把目录沉下去：用户点「大小 ▼」是想看最大的文件，不是想满列表找目录。
 */
fun fmSort(entries: List<FsEntry>, sort: FmSort): List<FsEntry> = entries.sortedWith { a, b ->
    if (a.isDir != b.isDir) {
        if (a.isDir) -1 else 1
    } else {
        val primary = when (sort.key) {
            FmSortKey.NAME -> fmCompareNames(a.name, b.name)
            FmSortKey.SIZE -> a.size.compareTo(b.size)
            FmSortKey.MODIFIED -> a.modifiedMs.compareTo(b.modifiedMs)
            FmSortKey.TYPE -> fmTypeLabel(a).compareTo(fmTypeLabel(b))
        }
        if (primary != 0) (if (sort.ascending) primary else -primary) else fmCompareNames(a.name, b.name)
    }
}

/** 多选：Ctrl 切换、Shift 连选、表头全选。不可变，界面每次换一个新对象。 */
data class FmSelection(val names: Set<String> = emptySet(), val anchor: String? = null) {
    val count: Int get() = names.size
    val isEmpty: Boolean get() = names.isEmpty()

    fun contains(name: String): Boolean = names.contains(name)

    fun tap(name: String, order: List<String>, ctrl: Boolean, shift: Boolean): FmSelection {
        if (shift) {
            val from = anchor
            if (from != null && from != name) {
                val start = order.indexOf(from)
                val end = order.indexOf(name)
                if (start >= 0 && end >= 0) {
                    val low = minOf(start, end)
                    val high = maxOf(start, end)
                    return FmSelection(order.subList(low, high + 1).toSet(), from)
                }
            }
            // 锚点不在当前页：退回单选，不猜一段不存在的区间。
            return FmSelection(setOf(name), name)
        }
        if (ctrl) {
            val next = names.toMutableSet()
            if (!next.remove(name)) next.add(name)
            return FmSelection(next, name)
        }
        return FmSelection(setOf(name), name)
    }

    fun all(order: List<String>): FmSelection = FmSelection(order.toSet(), order.firstOrNull())

    fun cleared(): FmSelection = FmSelection()

    /** 刷新后剔掉已经不在当前目录里的名字（否则会删到一条看不见的条目）。 */
    fun retained(visible: Collection<String>): FmSelection {
        val visibleSet = visible.toSet()
        return FmSelection(names.intersect(visibleSet), anchor?.takeIf { it in visibleSet })
    }
}

enum class FmSide { LOCAL, REMOTE }

fun fmSideLabel(side: FmSide): String = if (side == FmSide.LOCAL) "本机" else "被控端"

/** 同名冲突的处置。界面默认「跳过」：覆盖是不可逆的，不能是回车就中的默认值。 */
enum class FmConflict { SKIP, OVERWRITE, RENAME }

fun fmConflictLabel(policy: FmConflict): String = when (policy) {
    FmConflict.SKIP -> "跳过"
    FmConflict.OVERWRITE -> "覆盖"
    FmConflict.RENAME -> "重命名（自动加序号）"
}

/** `a.tar.gz` → (`a.tar`, `.gz`)；没有扩展名时后缀为空。 */
fun fmSplitExtension(name: String): Pair<String, String> {
    val dot = name.lastIndexOf('.')
    if (dot <= 0 || dot == name.length - 1) return name to ""
    return name.substring(0, dot) to name.substring(dot)
}

/** 从 1 开始试 `name (1).ext`、`name (2).ext`… 直到 [exists] 说没有。 */
fun fmUniqueName(name: String, exists: (String) -> Boolean): String {
    val (base, extension) = fmSplitExtension(name)
    var index = 1
    while (index < 1000) {
        val candidate = "$base ($index)$extension"
        if (!exists(candidate)) return candidate
        index++
    }
    return "$base (1000)$extension"
}

enum class FmKind { COPY, MOVE, DELETE, MKDIR, RENAME }

fun fmKindLabel(kind: FmKind): String = when (kind) {
    FmKind.COPY -> "复制"
    FmKind.MOVE -> "移动"
    FmKind.DELETE -> "删除"
    FmKind.MKDIR -> "新建文件夹"
    FmKind.RENAME -> "重命名"
}

data class FmFailure(val name: String, val reason: String) {
    fun label(): String = "$name：$reason"
}

/** 一次批量动作的结局。 */
data class FmSummary(
    val kind: FmKind,
    val total: Int,
    val succeeded: Int,
    val skipped: Int = 0,
    val failures: List<FmFailure> = emptyList(),
    val cancelled: Boolean = false,
) {
    fun label(): String {
        val text = StringBuilder(
            if (cancelled) "已取消（完成 $succeeded/$total）" else "完成 $succeeded/$total",
        )
        if (skipped > 0) text.append(" · 跳过 $skipped")
        if (failures.isNotEmpty()) text.append(" · 失败 ${failures.size}")
        return text.toString()
    }
}

/** 批量进度：N/M 完成 + 当前文件名 + 汇总。 */
data class FmJob(
    val kind: FmKind,
    val total: Int,
    val done: Int = 0,
    val currentName: String = "",
    val currentDone: Long = 0L,
    val currentTotal: Long = 0L,
    val summary: FmSummary? = null,
) {
    val running: Boolean get() = summary == null

    /** 0..1；总字节未知时为 null（进度条走不确定态），不编比例。 */
    val fraction: Float?
        get() = if (currentTotal <= 0L) null else (currentDone.toDouble() / currentTotal).toFloat().coerceIn(0f, 1f)

    fun label(): String {
        val done0 = summary
        if (done0 != null) return done0.label()
        val prefix = "$done/$total 完成"
        return if (currentName.isEmpty()) {
            "$prefix · 正在${fmKindLabel(kind)}"
        } else {
            "$prefix · 正在${fmKindLabel(kind)} $currentName"
        }
    }
}

/** 本机路径的接/切。手机上就是 `/`，根不能用「再上一级」走出去。 */
object FmPath {
    fun child(dir: String, name: String): String =
        if (dir.isEmpty() || dir == "/") "/$name" else if (dir.endsWith("/")) "$dir$name" else "$dir/$name"

    fun parent(path: String): String {
        if (path.isEmpty() || path == "/") return "/"
        val trimmed = path.trimEnd('/')
        val cut = trimmed.lastIndexOf('/')
        return if (cut <= 0) "/" else trimmed.substring(0, cut)
    }

    fun atRoot(path: String): Boolean = parent(path) == path
}

/** 面包屑：根 + 逐段。 */
fun fmBreadcrumb(path: String): List<Pair<String, String>> {
    val segments = mutableListOf("/" to "/")
    var accumulated = ""
    for (part in path.split('/')) {
        if (part.isEmpty()) continue
        accumulated = if (accumulated.isEmpty()) part else "$accumulated/$part"
        segments.add(part to accumulated)
    }
    return segments
}


/** 远端文件列表的 UI 无关快照。 */
data class FmRemoteSnapshot(
    val path: String = ".",
    val root: String = "",
    val entries: List<FsEntry> = emptyList(),
    val loading: Boolean = false,
    val errorText: String = "",
    val available: Boolean = true,
    val reason: String = "",
    val hasMore: Boolean = false,
)

/** 用户在同名冲突对话框里的处置；放在共享层，批量执行逻辑不依赖 Android UI。 */
data class FmConflictAnswer(val policy: FmConflict, val applyToAll: Boolean)

/** 远端元数据操作命令；UI 只提交意图，网络层再把它映射成协议消息。 */
sealed class FmRemoteMutation {
    data class MakeDirectory(val path: String) : FmRemoteMutation()
    data class Delete(val path: String, val recursive: Boolean) : FmRemoteMutation()
    data class Rename(val path: String, val name: String) : FmRemoteMutation()
    data class Move(val from: String, val to: String) : FmRemoteMutation()
}

/** 列表表头单元格的纯布局参数；宽度为 0 时使用权重布局。 */
data class FmSortCellSpec(
    val label: String,
    val key: FmSortKey,
    val weight: Float,
    val width: Int = 0,
)
