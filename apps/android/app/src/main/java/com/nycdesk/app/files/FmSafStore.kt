package com.nycdesk.app.files

import android.content.ContentResolver
import android.net.Uri
import android.provider.DocumentsContract
import java.io.File
import java.io.IOException

/**
 * SAF 授权目录（tree URI）的浏览与写操作。
 *
 * 为什么需要这一层：用户 2027-01-02 要求主控端在权限范围内能浏览/操作所有存储位置，
 * 包括用系统文件选择器授权的目录（SD 卡、云盘、其他提供方）。`MANAGE_EXTERNAL_STORAGE`
 * 只覆盖共享存储的路径，SAF tree 授权给的是 content:// 命名空间，必须走 DocumentsContract。
 *
 * 接口抽出来是为了让页面导航逻辑在 JVM 单测里用假实现驱动，不依赖真实 ContentResolver。
 */
interface FmSafOps {
    /** tree URI 的根 document id（进入授权目录时的起点）。 */
    fun rootDocId(treeUri: String): String

    /** 列一个 document 的子项；失败抛 IOException/SecurityException（调用方翻成人话）。 */
    fun list(treeUri: String, docId: String): List<FsEntry>

    /** 在 parentDocId 下建目录；返回 null = 成功，否则是给人看的原因。 */
    fun mkdir(treeUri: String, parentDocId: String, name: String): String?

    /** 改名（同目录内换基名）；返回 null = 成功。 */
    fun rename(treeUri: String, docId: String, newName: String): String?

    /** 递归删除一个 document（目录连同子项）；返回 null = 成功。 */
    fun delete(treeUri: String, docId: String): String?
}

/** 系统 ContentResolver + DocumentsContract 的真实实现（平台 API 都在 files/ 共享层）。 */
class AndroidSafOps(private val resolver: ContentResolver) : FmSafOps {

    override fun rootDocId(treeUri: String): String =
        DocumentsContract.getTreeDocumentId(Uri.parse(treeUri))

    override fun list(treeUri: String, docId: String): List<FsEntry> {
        val tree = Uri.parse(treeUri)
        val childrenUri = DocumentsContract.buildChildDocumentsUriUsingTree(tree, docId)
        val projection = arrayOf(
            DocumentsContract.Document.COLUMN_DOCUMENT_ID,
            DocumentsContract.Document.COLUMN_DISPLAY_NAME,
            DocumentsContract.Document.COLUMN_MIME_TYPE,
            DocumentsContract.Document.COLUMN_SIZE,
            DocumentsContract.Document.COLUMN_LAST_MODIFIED,
        )
        val cursor = try {
            resolver.query(childrenUri, projection, null, null, null)
        } catch (e: SecurityException) {
            throw IOException("没有权限读取这个 SAF 授权目录（授权可能已被系统收回）", e)
        } ?: throw IOException("系统没有返回这个 SAF 授权目录的内容（授权可能已失效）")
        val entries = mutableListOf<FsEntry>()
        cursor.use { c ->
            val idCol = c.getColumnIndex(DocumentsContract.Document.COLUMN_DOCUMENT_ID)
            val nameCol = c.getColumnIndex(DocumentsContract.Document.COLUMN_DISPLAY_NAME)
            val mimeCol = c.getColumnIndex(DocumentsContract.Document.COLUMN_MIME_TYPE)
            val sizeCol = c.getColumnIndex(DocumentsContract.Document.COLUMN_SIZE)
            val timeCol = c.getColumnIndex(DocumentsContract.Document.COLUMN_LAST_MODIFIED)
            while (c.moveToNext()) {
                val name = if (nameCol >= 0) c.getString(nameCol) else null
                if (name.isNullOrEmpty()) continue
                val mime = if (mimeCol >= 0) c.getString(mimeCol) else null
                val isDir = mime == DocumentsContract.Document.MIME_TYPE_DIR
                val size = if (!isDir && sizeCol >= 0 && !c.isNull(sizeCol)) c.getLong(sizeCol) else 0L
                val modified = if (timeCol >= 0 && !c.isNull(timeCol)) c.getLong(timeCol) else 0L
                val id = if (idCol >= 0) c.getString(idCol) ?: "" else ""
                entries.add(FsEntry(name, size, isDir, modified, id))
            }
        }
        return entries
    }

    override fun mkdir(treeUri: String, parentDocId: String, name: String): String? {
        val checked = checkedName(name) ?: return "名字不能为空，也不能包含 /"
        return runCatching {
            val parent = DocumentsContract.buildDocumentUriUsingTree(Uri.parse(treeUri), parentDocId)
            val created = DocumentsContract.createDocument(
                resolver,
                parent,
                DocumentsContract.Document.MIME_TYPE_DIR,
                checked,
            )
            if (created == null) {
                throw IOException("系统拒绝创建文件夹（这个授权目录可能只有只读权限）")
            }
        }.exceptionOrNull()?.let { safFailureText(it) }
    }

    override fun rename(treeUri: String, docId: String, newName: String): String? {
        val checked = checkedName(newName) ?: return "名字不能为空，也不能包含 /"
        return runCatching {
            val uri = DocumentsContract.buildDocumentUriUsingTree(Uri.parse(treeUri), docId)
            val renamed = DocumentsContract.renameDocument(resolver, uri, checked)
            if (renamed == null) {
                throw IOException("系统拒绝重命名（可能已有同名项目，或这个授权目录只有只读权限）")
            }
        }.exceptionOrNull()?.let { safFailureText(it) }
    }

    override fun delete(treeUri: String, docId: String): String? =
        runCatching { deleteTree(Uri.parse(treeUri), docId, 0) }
            .exceptionOrNull()?.let { safFailureText(it) }

    private fun deleteTree(tree: Uri, docId: String, depth: Int) {
        if (depth > 64) throw IOException("目录层级过深，拒绝删除")
        for (child in list(tree.toString(), docId)) {
            deleteTree(tree, child.docId, depth + 1)
        }
        val uri = DocumentsContract.buildDocumentUriUsingTree(tree, docId)
        if (!DocumentsContract.deleteDocument(resolver, uri)) {
            throw IOException("系统拒绝删除（这个授权目录可能只有只读权限）")
        }
    }

    private fun checkedName(raw: String): String? {
        val name = raw.trim()
        if (name in setOf("", ".", "..")) return null
        return name.takeUnless { it.contains('/') }
    }

    private fun safFailureText(error: Throwable): String = when (error) {
        is SecurityException -> "没有写入权限：这个 SAF 授权目录可能只有只读授权，或授权已被系统收回"
        is IOException -> error.message?.takeIf { it.isNotBlank() } ?: "系统拒绝了这次操作"
        else -> error.message?.takeIf { it.isNotBlank() } ?: "系统拒绝了这次操作"
    }
}

/** 已持久授权的 SAF tree 目录（系统设置/选择器授权后长期有效；被收回时自动消失）。 */
fun safTreeRoots(resolver: ContentResolver): List<FmRoot> {
    val roots = mutableListOf<FmRoot>()
    val seen = HashSet<String>()
    val permissions = runCatching { resolver.persistedUriPermissions }.getOrDefault(emptyList())
    for (permission in permissions) {
        if (!permission.isReadPermission) continue
        val uri = permission.uri.toString()
        if (!uri.contains("/tree/")) continue
        if (!seen.add(uri)) continue
        roots.add(FmRoot("授权目录：${fmSafTreeDisplay(uri)}", File(uri), readable = true, treeUri = uri))
    }
    return roots
}

fun fmEnterSafRoot(state: FmPageState, saf: FmSafOps, root: FmRoot) {
    val docId = saf.rootDocId(root.treeUri)
    state.localSafTree = root.treeUri
    state.localSafLabel = root.label
    state.localSafTrail = mutableListOf(docId to root.label)
    state.localSafDocId = docId
    state.atRootList = false
    state.localError = ""
    state.selection = FmSelection()
    fmOpenSaf(state, saf, docId)
}

fun fmOpenSaf(state: FmPageState, saf: FmSafOps, docId: String) {
    state.localSafDocId = docId
    state.localError = ""
    val result = runCatching { saf.list(state.localSafTree, docId) }
    state.localEntries = result.getOrElse { error ->
        state.localError = fmDescribeLocalListError(error, null)
        emptyList()
    }
    state.selection = state.selection.retained(state.localEntries.map { it.name })
}

/** 清空 SAF 导航状态（进入普通本地根、回位置表时调用，避免 inSaf 残留污染普通目录）。 */
fun fmClearSafState(state: FmPageState) {
    state.localSafTree = ""
    state.localSafLabel = ""
    state.localSafDocId = ""
    state.localSafTrail = mutableListOf()
}

fun fmLeaveSaf(state: FmPageState) {
    state.localEntries = emptyList()
    state.localError = ""
    state.startRootList()
}

/** 进入 SAF 子目录；返回 false 表示不是目录或没有 document id。 */
fun fmSafEnter(state: FmPageState, saf: FmSafOps, entry: FsEntry): Boolean {
    if (!state.inSaf || !entry.isDir || entry.docId.isEmpty()) return false
    state.localSafTrail.add(entry.docId to entry.name)
    fmOpenSaf(state, saf, entry.docId)
    return true
}

/** SAF 侧的「上一级」：回父目录，到顶回位置表。返回 true 表示已处理。 */
fun fmSafUp(state: FmPageState, saf: FmSafOps): Boolean {
    if (!state.inSaf) return false
    if (state.localSafTrail.size <= 1) {
        fmLeaveSaf(state)
        return true
    }
    state.localSafTrail.removeAt(state.localSafTrail.lastIndex)
    fmOpenSaf(state, saf, state.localSafTrail.last().first)
    return true
}

fun fmSafCurrentPath(state: FmPageState): String = buildString {
    append("SAF：")
    append(state.localSafTrail.joinToString("/") { it.second })
}

