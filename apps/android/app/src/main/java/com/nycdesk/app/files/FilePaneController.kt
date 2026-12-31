package com.nycdesk.app.files

import android.content.Context
import android.content.Intent
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.TextView
import android.widget.Toast
import com.nycdesk.app.net.ContentFileSource
import com.nycdesk.app.net.FileTransferController
import com.nycdesk.app.net.FileTransferSnapshot
import com.nycdesk.app.net.FileTransferText
import com.nycdesk.app.net.IncomingOffer
import com.nycdesk.app.net.TransferRow
import com.nycdesk.app.net.TransferStage
import com.nycdesk.app.R
import com.nycdesk.app.protocol.FileRejectReason
import com.nycdesk.app.view.UiPalette
import java.util.concurrent.ExecutorService

/**
 * 会话文件传输的接线：发送文件 / 传输列表 / 接收要约 / 两行通道状态（NYCD-141）。
 *
 * 这一块原来挂在画面页的「文件」浮层上，2026-12-31（NYCD-494）起并入全屏文件管理页的
 * 「传输」区：入口只剩控制页「文件」整行点击（一个入口、一个页面），浮层与它的两个按钮
 * 一起删掉。[transferSection] 建一次、由文件管理页每次打开时挂进页面；之后只 [render]。
 *
 * 这里只做接线：行的样子、进度文案、拒收判据分别由 [FileTransferText] 与
 * [FileTransferSnapshot] 提供，本类不新增任何协议或业务判断。
 */
interface FilePaneHost {
    /** 设计令牌里的 dp 换算（与页面其它控件同一把尺子）。 */
    fun dp(value: Int): Int

    /** 主线程投递（本类里有几处 I/O 回来后的提示）。 */
    fun postUi(block: () -> Unit)

    /** 让系统文件选择器出马（SAF）。 */
    fun startPickFile(intent: Intent, requestCode: Int)

    /** 当前会话的传输控制器；null = 没有会话。 */
    fun transferController(): FileTransferController?

    /** SAF 回来的文件在后台线程打开，用的是 Activity 的那条单线程。 */
    val fileExecutor: ExecutorService

    /** 对端拒收（Unsupported / Denied）：控制页的文件行要当场变灰。同一条原因不重复上报。 */
    fun fileRejection(detail: String)

    /** 传输区内容变了：控制页文件行的可用性要跟着重算。 */
    fun onFilePaneUpdated()
}

/** 文件管理页「传输」区的生命周期与内容；[transferSection] 建一次，之后只 [render]。 */
class FilePaneController(
    private val host: FilePaneHost,
    private val context: Context,
    /** 让全屏文件管理页处于打开状态：SAF 选完文件回来时，进度要落在看得见的页面上。 */
    private val onOpenManager: () -> Unit,
    /**
     * 「粘贴远端剪贴板」：剪贴板状态行就画在传输区里，而「看见有内容」和「把它拿过来」
     * 必须是同一个地方的两个动作 —— 分开就会出现「状态说有 22 字节，但没有任何按钮能拿到它」
     * （2026-12-22 真机就是这个状态）。
     *
     * 为什么是构造参数而不是 [FilePaneHost] 的方法：接口已经 8 个函数，detekt 的
     * `TooManyFunctions` 阈值就是 11 —— 加进去要么抬基线（不许），要么把别的函数挤出去。
     * 而它和 [onOpenManager] 是同一类东西（"传输区上的按钮要 Activity 去做一件事"），
     * 放一起才对。
     */
    private val onPasteRemote: () -> Unit,
) {
    /** 最近一次快照：传输区与拒收回写都读它。 */
    var snapshot: FileTransferSnapshot = FileTransferSnapshot()
        private set

    private var section: LinearLayout? = null
    private var rowsContainer: LinearLayout? = null
    private var offersContainer: LinearLayout? = null
    private var channelNote: TextView? = null
    private var clipboardNote: TextView? = null

    /**
     * 文件通道状态行的**文本**，与 [channelNote] 分开存。
     *
     * 为什么必须分开：传输区是文件管理页第一次打开时才建的，而公告与拨号结果都在会话
     * 开始那一刻就定了 —— 那时控件还不存在。只写控件的话这行字**永远**写不进去
     * （2026-12-22 真机实测：面板打开后既没有「已连接」也没有「已退回会话通道」）。
     * 文本先落在这里，控件建好时补画一次。
     */
    private var channelNoteText: String = ""

    /** 远端剪贴板状态行的文本：与文件通道状态**各存各的**，两行互不覆盖。 */
    private var clipboardNoteText: String = ""
    private var pendingUploadTarget: String = ""

    /**
     * 让系统文件选择器出马（SAF `ACTION_OPEN_DOCUMENT`）。
     *
     * 为什么不用 `GET_CONTENT`：`OPEN_DOCUMENT` 给的是**长期可读的 content URI** 与真实
     * 大小，而这份文件可能要读好几分钟；`GET_CONTENT` 的实现方可能给一个一次性临时副本，
     * 传一半就没了。类型用通配（任意文件）：传文件就是"任意文件"，不该只让用户挑图片。
     */
    @Suppress("TooGenericExceptionCaught") // 打不开选择器由厂商实现决定抛什么（ANFE / SecurityException / 其它）；
    fun pickForSend(targetDir: String = "") {
        pendingUploadTarget = targetDir
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "*/*"
        }
        try {
            host.startPickFile(intent, REQ_PICK_FILE)
        } catch (e: Exception) {
            Toast.makeText(context, "打不开系统文件选择器：${e.message}", Toast.LENGTH_LONG).show()
        }
    }

    /**
     * 开始发送一个 SAF 文件。打开 fd 是 I/O，放后台线程；主线程先把文件管理页摆出来 ——
     * 用户点了「发送文件」，最迟一次点击内就该看到进度（它画在页面的「传输」区里，
     * 不再像旧浮层那样开在 GONE 的画面页里、点了发送什么都看不到）。
     */
    @Suppress("TooGenericExceptionCaught") // 漏接任何一个平台异常 = 点了没反应，用户看不到原因。
    fun startSend(uri: android.net.Uri) {
        val controller = host.transferController()
        if (controller == null) {
            Toast.makeText(context, "当前没有会话，无法发送文件", Toast.LENGTH_SHORT).show()
            return
        }
        onOpenManager()
        host.fileExecutor.execute {
            val source = try {
                ContentFileSource.open(context.contentResolver, uri)
            } catch (e: Exception) {
                host.postUi {
                    Toast.makeText(
                        context,
                        "读不了这个文件：${e.message ?: e.javaClass.simpleName}",
                        Toast.LENGTH_LONG,
                    ).show()
                }
                return@execute
            }
            if (!controller.send(source, targetDir = pendingUploadTarget)) {
                host.postUi {
                    Toast.makeText(context, "还有一份文件在传，等它结束再发下一份", Toast.LENGTH_SHORT).show()
                }
            }
        }
    }

    /**
     * 建（或取回）文件管理页里的「传输」区：标题 + 粘贴远端剪贴板 + 两行状态 + 要约 + 传输行。
     *
     * 空态只占一行（标题 + 粘贴入口），有状态 / 传输 / 要约时才在下面展开对应行 ——
     * 没有任何内容时不在目录列表上方堆一块空面板。
     * 每次打开文件管理页都会新建一个页面宿主，所以取回时先把它从上一个父容器摘下来。
     * 两行状态（文件通道 / 远端剪贴板）各占一个 TextView，后写的不会把先写的盖掉。
     */
    fun transferSection(): LinearLayout {
        section?.let { existing ->
            (existing.parent as? ViewGroup)?.removeView(existing)
            return existing
        }
        // 这一页是浅色页面（不是压在远端画面上的深色浮层）：字色与按钮色走 colors.xml 的页面令牌。
        val ink = context.getColor(R.color.nyc_text)
        val muted = context.getColor(R.color.nyc_text_muted)
        val accent = context.getColor(R.color.nyc_primary)
        // 页内动作按钮与标题栏「发送文件 / 关闭」同一种样子（主色字 + 透明底，不用浮层的深色砖）。
        val actionButton = { label: String, description: String, onClick: () -> Unit ->
            TextView(context).apply {
                text = label
                textSize = 12f
                gravity = Gravity.CENTER
                setTextColor(accent)
                setPadding(host.dp(8), host.dp(10), host.dp(8), host.dp(10))
                contentDescription = description
                isClickable = true
                isFocusable = true
                setOnClickListener { onClick() }
            }
        }
        val root = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(host.dp(12), host.dp(6), host.dp(12), host.dp(6))
        }
        val header = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        header.addView(
            TextView(context).apply {
                text = "传输"
                textSize = 13f
                setTextColor(ink)
                setTypeface(typeface, android.graphics.Typeface.BOLD)
            },
            LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f),
        )
        // 「粘贴远端剪贴板」：状态行就在下面，看见有内容就得能把它拿过来。
        // 没有远端内容时按钮照样在（点了会说"远端剪贴板里没有可粘贴的内容"）—— 隐藏它
        // 会让用户以为这个功能不存在，而"为什么点了没反应"比"这里没有东西"更难解释。
        header.addView(
            actionButton("粘贴远端剪贴板", "粘贴远端剪贴板：把被控端剪贴板的内容拉到本机") {
                onPasteRemote()
            },
        )
        root.addView(header)
        val noteLine = {
            TextView(context).apply {
                text = ""
                textSize = 11f
                setTextColor(muted)
                setPadding(0, host.dp(4), 0, 0)
                visibility = View.GONE
            }
        }
        // 文件通道状态：走的是独立连接还是会话内文件族，用户必须能看见 ——
        // 「传大文件时画面卡」的根因就是后者，而界面上没有任何一处说过这件事。
        channelNote = noteLine()
        root.addView(channelNote)
        // 远端剪贴板状态：与文件通道状态各占一行、互不覆盖（旧浮层共用一个 TextView，后写盖先写）。
        clipboardNote = noteLine()
        root.addView(clipboardNote)
        offersContainer = LinearLayout(context).apply { orientation = LinearLayout.VERTICAL }
        root.addView(offersContainer)
        rowsContainer = LinearLayout(context).apply { orientation = LinearLayout.VERTICAL }
        root.addView(rowsContainer)
        // 传输区建好之前就到的状态（公告/拨号结果在会话开始那一刻）在这里补画。
        renderFileChannel(channelNoteText)
        renderClipboardStatus(clipboardNoteText)
        fillTransferLists(rowsContainer, offersContainer, snapshot)
        section = root
        return root
    }

    /**
     * 文件通道状态一行（连上 / 连不上 / 断了）。
     *
     * 为什么必须显示：文件通道连不上时功能**不会消失**（退回会话内文件族），于是
     * 「传大文件时画面卡」会重新出现，而界面上没有任何一处说过它退回去了。
     */
    fun renderFileChannel(text: String) {
        // 文本先落字段：控件是传输区第一次被打开时才建的，那时公告与拨号结果早就定了。
        // 只写控件的话这行字**永远**写不进去（2026-12-22 真机：面板打开后既没有
        // 「已连接」也没有「已退回会话通道」）。控件在就当场画，不在就等建区时补画。
        channelNoteText = text
        val note = channelNote ?: return
        note.text = text
        note.visibility = if (text.isEmpty()) View.GONE else View.VISIBLE
    }

    /**
     * 远端剪贴板状态一行（对侧公告 / 内容已到 / 写不进本机）。
     *
     * 与 [renderFileChannel] 各写各的控件：旧浮层两行共用一个 TextView，后写的那行会把
     * 先写的盖掉，于是「文件通道走哪条路」和「远端剪贴板有什么」永远只能看见一条。
     */
    fun renderClipboardStatus(text: String) {
        clipboardNoteText = text
        val note = clipboardNote ?: return
        note.text = text
        note.visibility = if (text.isEmpty()) View.GONE else View.VISIBLE
    }

    /** 画一份新快照：传输行 / 要约 + 拒收说明，最后通知页面重算。 */
    fun render(next: FileTransferSnapshot) {
        snapshot = next
        fillTransferLists(rowsContainer, offersContainer, next)
        noteFileRejection(next)
        host.onFilePaneUpdated()
    }

    /** 把一份快照画进一组（行 / 要约）控件。 */
    private fun fillTransferLists(
        rows: LinearLayout?,
        offers: LinearLayout?,
        current: FileTransferSnapshot,
    ) {
        if (rows == null || offers == null) return
        rows.removeAllViews()
        for (row in current.rows) rows.addView(fileRowView(row))
        offers.removeAllViews()
        for (offer in current.offers) offers.addView(fileOfferView(offer))
    }

    /**
     * 对端拒收文件：把原因交给控制页，文件那一行当场变灰（COL-267 用例⑨）。
     *
     * 判据用 [FileTransferText] 自己那两句，而不是在这里另拼一份中文：两处各写一份，
     * 改了一处另一处就永远不命中，表现是「对端不支持文件」时那一行照旧可点 —— 而用户点
     * 提交之后仍然什么也不会发生。重复的同一条原因不再重复上报。
     */
    private fun noteFileRejection(current: FileTransferSnapshot) {
        val unsupported = FileTransferText.rejectReason(FileRejectReason.Unsupported)
        val denied = FileTransferText.rejectReason(FileRejectReason.Denied)
        val hit = current.rows.firstOrNull {
            it.stage == TransferStage.FAILED && (it.detail == unsupported || it.detail == denied)
        } ?: return
        host.fileRejection(hit.detail)
    }

    /** 一行传输：文件名 / 进度 / 状态 / 取消。**失败的那一行留在传输区上**，不静默消失。 */
    private fun fileRowView(row: TransferRow): View {
        val ink = context.getColor(R.color.nyc_text)
        val muted = context.getColor(R.color.nyc_text_muted)
        val accent = context.getColor(R.color.nyc_primary)
        val column = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(0, host.dp(6), 0, host.dp(6))
        }
        column.addView(
            TextView(context).apply {
                text = row.name
                textSize = 13f
                setTextColor(ink)
                isSingleLine = true
            },
        )
        column.addView(
            TextView(context).apply {
                text = FileTransferText.progress(
                    row.sentBytes, row.totalBytes, row.rateBytesPerSecond, row.etaMs,
                )
                textSize = 11f
                setTextColor(muted)
            },
        )
        column.addView(
            TextView(context).apply {
                text = FileTransferText.status(row)
                textSize = 11f
                // 失败/被拒是红，成功是绿，进行中是主色：三种结局在传输区上一眼分得开。
                setTextColor(
                    when (row.stage) {
                        TransferStage.FAILED -> context.getColor(R.color.nyc_danger)
                        TransferStage.DONE -> context.getColor(R.color.nyc_success)
                        TransferStage.CANCELLED -> muted
                        else -> accent
                    },
                )
            },
        )
        val rowButton = { label: String, description: String, onClick: () -> Unit ->
            TextView(context).apply {
                text = label
                textSize = 12f
                gravity = Gravity.CENTER
                setTextColor(accent)
                setPadding(host.dp(8), host.dp(8), host.dp(8), host.dp(8))
                contentDescription = description
                isClickable = true
                isFocusable = true
                setOnClickListener { onClick() }
            }
        }
        if (row.active && row.stage != TransferStage.HASHING) {
            // 暂停/继续只有独立文件通道支持（会话内文件族没有 file_task_control）。
            // 退回那条路时按钮不出现，而不是点了没反应。
            if (row.stage == TransferStage.SENDING) {
                column.addView(
                    if (row.paused) {
                        rowButton("继续", "继续传输 " + row.name) { host.transferController()?.resume(row.id) }
                    } else {
                        rowButton("暂停", "暂停传输 " + row.name) { host.transferController()?.pause(row.id) }
                    },
                )
            }
            column.addView(
                rowButton("取消发送", "取消发送 " + row.name) {
                    host.transferController()?.cancel(row.id)
                },
            )
        }
        if (row.stage == TransferStage.FAILED && row.retryable) {
            column.addView(
                rowButton("重试", "重试发送 " + row.name) {
                    host.transferController()?.retry(row.id)
                },
            )
        }
        return column
    }

    /**
     * 一条接收要约：文件名与大小摆在按钮旁边，两个显式按钮。
     *
     * 「接收」把要约交给接收端（落盘到应用专属目录，整文件 SHA-256 校验通过才算成功）；
     * 拿不到可写目录或已有一份在收时如实回 Unsupported，并在传输区上留一行原因。
     */
    private fun fileOfferView(offer: IncomingOffer): View {
        val ink = context.getColor(R.color.nyc_text)
        val accent = context.getColor(R.color.nyc_primary)
        val column = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(0, host.dp(6), 0, host.dp(6))
        }
        column.addView(
            TextView(context).apply {
                text = FileTransferText.offer(offer.name, offer.size)
                textSize = 12f
                setTextColor(ink)
            },
        )
        val row = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, host.dp(4), 0, 0)
        }
        val offerButton = { label: String, description: String, accept: Boolean ->
            TextView(context).apply {
                text = label
                textSize = 12f
                gravity = Gravity.CENTER
                setTextColor(accent)
                setPadding(host.dp(8), host.dp(10), host.dp(8), host.dp(10))
                contentDescription = description
                isClickable = true
                isFocusable = true
                setOnClickListener { host.transferController()?.decideOffer(offer.id, accept = accept) }
            }
        }
        row.addView(
            offerButton("接收", "接收 " + offer.name, true),
            LinearLayout.LayoutParams(0, host.dp(UiPalette.TOUCH_DP), 1f),
        )
        row.addView(
            offerButton("拒绝", "拒绝 " + offer.name + "（把原因回给对端）", false),
            LinearLayout.LayoutParams(0, host.dp(UiPalette.TOUCH_DP), 1f),
        )
        column.addView(row)
        return column
    }

    companion object {
        /** SAF 选文件的请求码（Activity 的 `onActivityResult` 认这一个）。 */
        const val REQ_PICK_FILE = 0x4A21
    }
}
