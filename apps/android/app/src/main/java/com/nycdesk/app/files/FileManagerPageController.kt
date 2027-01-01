package com.nycdesk.app.files

import android.content.ActivityNotFoundException
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Environment
import android.provider.Settings
import android.view.View
import android.view.ViewGroup
import android.widget.FrameLayout
import com.nycdesk.app.net.FmRemoteOperations
import com.nycdesk.app.net.RemoteFileBrowser
import com.nycdesk.app.protocol.FileBrowseMsg
import com.nycdesk.app.view.FileManagerView
import com.nycdesk.app.view.Ui

/**
 * 文件管理全屏页的接线：本机位置表 / 被控端数据源 / 打开与关闭 / 返回键那一层。
 *
 * 手机没有「独立窗口」，这一页是盖住控制页的一整页；页面本体（[FileManagerView]）
 * 只管画与导航，本类管它挂在谁身上、从哪儿取数据。页面 z 序与返回键仍由 Activity 决定 ——
 * 那是「哪一层在最上面」的问题，不是文件的事。
 */
interface FileManagerPageHost {
    /** 页面的宿主容器（Activity 的会话页 stage）。 */
    val filePaneHostView: FrameLayout

    /** 当前会话的被控端浏览器；null = 没有会话。 */
    fun remoteBrowserOrNull(): RemoteFileBrowser?

    /** 当前会话的远端写操作通道（建/删/改名/移动）。 */
    fun remoteOpsOrNull(): FmRemoteOperations?

    /** 进连接日志（与页面其它说明同一条时间线）。 */
    fun note(text: String)

    /** 文件管理页已打开 / 已关闭：控制页「文件」那一行的状态跟着页面走（filesOpen）。 */
    fun onFilesPageOpened()

    fun onFilesPageClosed()
}

/** 全屏文件管理页的生命周期与数据接线。 */
class FileManagerPageController(
    private val host: FileManagerPageHost,
    private val context: Context,
    private val ui: Ui,
    /** 页内「传输」区（两行状态 / 粘贴远端剪贴板 / 传输行 / 要约）：由 FilePaneController 建。 */
    private val transferSection: () -> View? = { null },
    /** 页内「发送文件」入口：开系统选择器；选完回来进度就画在这一页的「传输」区里。 */
    private val onSendFile: () -> Unit,
) {
    /** 页面本体；null = 没打开。 */
    var manager: FileManagerView? = null
        private set

    fun isOpen(): Boolean = manager != null

    /**
     * 打开文件管理全屏页：盖住控制页，返回键先关它（会话不断）。
     *
     * 本机侧不再拿 `getExternalFilesDir()` 当根（那不是用户的存储：里面只有本应用写的文件，
     * 而且它的父目录 `Android/data` 在 Android 11+ 不允许列举）。根是一张位置表，
     * 见 [localRoots] 与 `LocalRoots.kt` 里的现场说明。
     */
    fun openManager() {
        if (manager != null) return
        // 传输区是复用的同一个视图：挂进新页面之前先从上一个页面摘下，否则 addView 会因已有父容器抛异常。
        val transfer = transferSection()
        (transfer?.parent as? ViewGroup)?.removeView(transfer)
        val view = FileManagerView(
            context = context,
            ui = ui,
            store = LocalFileStore(),
            roots = localRoots(),
            remote = remoteSource(),
            onStorageAccess = { openStorageSettings() },
            // 手机 → 电脑的入口就在这一页的标题栏（2026-12-18）：它走的是
            // 原有的 pickForSend()/startSend() 链路，不另造一条传输路径。
            transferView = transfer,
            onSendFile = onSendFile,
            onClose = { closeManager() },
            saf = AndroidSafOps(context.contentResolver),
            onAddSafTree = { fmPickSafTree(context, REQ_PICK_TREE) },
        )
        host.filePaneHostView.addView(
            view,
            FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT,
            ),
        )
        manager = view
        host.onFilesPageOpened()
    }

    /**
     * 本机侧的位置表（顺序按用户找文件的习惯：整机 → 下载 → 文档 → 图片 → 相机 → 电影 → 本应用）。
     *
     * 旧版只有应用专属目录一条，用户看到的是「一个空目录 + 上一级之后什么都没有」。
     * 能否列举**现场探测**（[fmCanList]，不看 `Environment.isExternalStorageManager()`——
     * 两者会不一致，而用户看到的就是列表有没有东西）；同一物理目录去重。
     */
    private fun localRoots(): List<FmRoot> {
        val primary = Environment.getExternalStorageDirectory()
        val candidates = mutableListOf(FmRoot("整机存储", primary))
        candidates.addAll(fmRemovableRoots(context, primary))
        candidates += FmRoot("下载", Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS))
        candidates += FmRoot("文档", Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOCUMENTS))
        candidates += FmRoot("图片", Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_PICTURES))
        candidates += FmRoot("相机", Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DCIM))
        candidates += FmRoot("电影", Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_MOVIES))
        (context.getExternalFilesDir(null) ?: context.filesDir).let {
            candidates.add(FmRoot("本应用目录（无需授权）", it))
        }
        // SAF 授权目录（用户通过「授权目录」添加的 SD 卡/其它提供方目录）单独追加：
        // 它们不是 java.io.File 路径，不能进 fmUsableRoots 的现场探测/去重。
        return fmUsableRoots(candidates) + safTreeRoots(context.contentResolver)
    }

    /** 送用户去「所有文件访问」那一页；授权回来 Activity 的 `onResume` 会重新探测位置表。 */
    private fun openStorageSettings() {
        if (Environment.isExternalStorageManager()) return
        val appUri = Uri.parse("package:" + context.packageName)
        try {
            context.startActivity(Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION, appUri))
        } catch (e: ActivityNotFoundException) {
            try {
                context.startActivity(Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION))
            } catch (e2: ActivityNotFoundException) {
                host.note("这台系统没有「所有文件访问」设置页（${e.message ?: "无入口"}）：${e2.message ?: "无入口"}")
            }
        }
    }

    fun closeManager() {
        val view = manager ?: return
        host.filePaneHostView.removeView(view)
        manager = null
        host.onFilesPageClosed()
    }

    /** 从系统授权页回来（或存储状态变化）后重算位置表：读不到的那几条当场变成可进入；SAF 选择器返回时切回位置页给反馈。 */
    fun onRootsChanged(revealRoots: Boolean = false) {
        manager?.setRoots(localRoots(), revealRoots = revealRoots)
    }

    /**
     * 远端目录刷新（被控端那一侧）：页面自己决定画什么。
     *
     * 快照现取（`remoteSnapshot()` 读浏览器此刻的 current），不缓存调用方塞进来的那份 ——
     * 上一版在这里另存了一个字段，但全仓库没有任何地方读它，留着只会让下一次改动以为它有用。
     */
    fun refreshRemote() {
        manager?.onRemoteSnapshot(remoteSnapshot())
    }

    /** 会话结束时把远端侧切成「不可用」，说明原因（页面就不会停在上一场的目录上）。 */
    fun onSessionEnded() {
        manager?.onRemoteSnapshot(
            FmRemoteSnapshot(available = false, reason = "会话已结束：重新连上被控端再浏览对方文件"),
        )
    }

    companion object {
        /** SAF 目录选择器的请求码（MainActivity.onActivityResult 认这一个）。 */
        const val REQ_PICK_TREE = 0x4A23
    }

    private fun remoteSnapshot(): FmRemoteSnapshot {
        val browser = host.remoteBrowserOrNull()
            ?: return FmRemoteSnapshot(available = false, reason = "当前没有会话：先连上被控端再浏览对方文件")
        val current = browser.current
        return FmRemoteSnapshot(
            path = current.path,
            root = current.root,
            entries = current.entries.map { FsEntry(it.name, it.size, it.isDir) },
            loading = current.loading,
            errorText = current.errorText,
            available = true,
        )
    }

    /** 文件管理页里「被控端」那一侧的数据源（浏览已接入；写操作等能力层）。 */
    private fun remoteSource(): FmRemoteSource = object : FmRemoteSource {
        override fun snapshot(): FmRemoteSnapshot = remoteSnapshot()
        override fun start() { host.remoteBrowserOrNull()?.start() }
        override fun enter(name: String) { host.remoteBrowserOrNull()?.enter(name) }
        override fun up() { host.remoteBrowserOrNull()?.up() }
        override fun refresh() { host.remoteBrowserOrNull()?.refresh() }
        override val opsAvailable: Boolean
            get() = host.remoteOpsOrNull() != null && host.remoteBrowserOrNull() != null
        override val opsReason: String
            get() = when {
                host.remoteBrowserOrNull() == null ->
                    "当前没有会话：先连上被控端再浏览对方文件"
                else ->
                    "跨机复制 / 移动到对侧要走传输通道，这一版先接被控端本机四项：新建 / 删除 / 改名 / 移动"
            }
        override fun pathFor(dir: String, name: String): String = FileBrowseMsg.childPath(dir, name)
        override fun mutate(mutation: FmRemoteMutation, callback: (String?) -> Unit) {
            val ops = host.remoteOpsOrNull()
            if (ops == null) {
                callback(opsReason)
                return
            }
            when (mutation) {
                is FmRemoteMutation.MakeDirectory -> ops.makeDirectory(mutation.path, callback)
                is FmRemoteMutation.Delete -> ops.delete(mutation.path, mutation.recursive, callback)
                is FmRemoteMutation.Rename -> ops.rename(mutation.path, mutation.name, callback)
                is FmRemoteMutation.Move -> ops.move(mutation.from, mutation.to, callback)
            }
        }
    }
}
