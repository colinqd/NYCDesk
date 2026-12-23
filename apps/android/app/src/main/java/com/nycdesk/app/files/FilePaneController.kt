package com.nycdesk.app.files

import android.content.Context
import android.content.Intent
import android.graphics.Color
import android.view.View
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import com.nycdesk.app.net.ContentFileSource
import com.nycdesk.app.net.FileTransferController
import com.nycdesk.app.net.FileTransferSnapshot
import com.nycdesk.app.net.FileTransferText
import com.nycdesk.app.net.IncomingOffer
import com.nycdesk.app.net.TransferRow
import com.nycdesk.app.net.TransferStage
import com.nycdesk.app.protocol.FileRejectReason
import com.nycdesk.app.view.UiPalette
import java.util.concurrent.ExecutorService

/**
 * 会话页「文件」面板的接线：发送文件 / 传输列表 / 接收要约（NYCD-141）。
 *
 * 为什么单独一层：这块面板与文件管理全屏页是**两个**入口，却一直挂在 `MainActivity` 里、
 * 共用同一份字段。搬出来之后 Activity 只回答两个问题「现在有会话吗」「这块面板要不要画」，
 * 面板自己的控件、选文件链路、结局文案都在一起，改一处不用在 1 万行里找三处。
 *
 * 这里只做接线：行的样子、进度文案、拒收判据分别由 [FileTransferText] 与
 * [FileTransferSnapshot] 提供，本类不新增任何协议或业务判断。
 */
interface FilePaneHost {
    /** 设计令牌里的 dp 换算（与页面其它控件同一把尺子）。 */
    fun dp(value: Int): Int

    /** 统一的面板按钮（外壳、描边、触摸尺寸都由它决定）。 */
    fun barButton(label: String, onClick: () -> Unit): TextView

    /** 统一的面板外壳（抓手 / 标题 / 关闭）。 */
    fun sheetContainer(title: String, closeDescription: String): LinearLayout

    /** 面板正文统一走滚动容器。 */
    fun scrollBody(content: View): ScrollView

    /** 主线程投递（本类里有几处 I/O 回来后的提示）。 */
    fun postUi(block: () -> Unit)

    /** 把会话页叠加层切到「文件面板」。 */
    fun showFileOverlay()

    /** 让系统文件选择器出马（SAF）。 */
    fun startPickFile(intent: Intent, requestCode: Int)

    /** 当前会话的传输控制器；null = 没有会话。 */
    fun transferController(): FileTransferController?

    /** SAF 回来的文件在后台线程打开，用的是 Activity 的那条单线程。 */
    val fileExecutor: ExecutorService

    /** 对端拒收（Unsupported / Denied）：控制页的文件按钮要当场变灰。同一条原因不重复上报。 */
    fun fileRejection(detail: String)

    /** 面板内容变了：底栏槽位状态与页面可用性要跟着重算。 */
    fun onFilePaneUpdated()
}

/** 一块面板的生命周期与内容；[buildSheet] 建一次，之后只 [render]。 */
class FilePaneController(
    private val host: FilePaneHost,
    private val context: Context,
    /** 「文件管理…」按钮：全屏页由 Activity 那一层打开（它管页面 z 序与返回键）。 */
    private val onOpenManager: () -> Unit,
    /**
     * 「粘贴远端剪贴板」：剪贴板状态行就画在这块面板里，而「看见有内容」和「把它拿过来」
     * 必须是同一个地方的两个动作 —— 分开就会出现「面板说有 22 字节，但没有任何按钮能拿到它」
     * （2026-12-22 真机就是这个状态）。
     *
     * 为什么是构造参数而不是 [FilePaneHost] 的方法：接口已经 10 个函数，detekt 的
     * `TooManyFunctions` 阈值就是 11 —— 加进去要么抬基线（不许），要么把别的函数挤出去。
     * 而它和 [onOpenManager] 是同一类东西（"面板上的按钮要 Activity 去做一件事"），
     * 放一起才对。
     */
    private val onPasteRemote: () -> Unit,
) {
    /** 文件面板本体（会话页里那块浮层）；null = 还没建。 */
    var panel: LinearLayout? = null
        private set

    /** 最近一次快照：底栏槽位的小字与强调态都读它。 */
    var snapshot: FileTransferSnapshot = FileTransferSnapshot()
        private set

    private var rowsContainer: LinearLayout? = null
    private var offersContainer: LinearLayout? = null
    private var emptyHint: TextView? = null
    private var channelNote: TextView? = null

    /**
     * 文件通道状态行的**文本**，与 [channelNote] 分开存。
     *
     * 为什么必须分开：`channelNote` 是面板第一次被打开时才建的，而公告与拨号结果都在
     * 会话开始那一刻就定了 —— 那时面板还不存在。只写控件的话这行字**永远**写不进去
     * （2026-12-22 真机实测：面板打开后既没有「已连接」也没有「已退回会话通道」）。
     * 文本先落在这里，控件建好时补画一次。
     */
    private var channelNoteText: String = ""
    private var pendingUploadTarget: String = ""

    /**
     * 「发送文件」这一条路要把面板打开：SAF 回来时用户最迟一次点击内就该看到东西。
     */
    fun openSheet() {
        host.showFileOverlay()
    }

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
     * 开始发送一个 SAF 文件。打开 fd 是 I/O，放后台线程；主线程只负责把面板摆出来 ——
     * 用户点了「发送文件」，最迟一次点击内就该看到东西。
     */
    @Suppress("TooGenericExceptionCaught") // 漏接任何一个平台异常 = 点了没反应，用户看不到原因。
    fun startSend(uri: android.net.Uri) {
        val controller = host.transferController()
        if (controller == null) {
            Toast.makeText(context, "当前没有会话，无法发送文件", Toast.LENGTH_SHORT).show()
            return
        }
        openSheet()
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
     * 建文件面板：标题栏（抓手 / 标题 / 关闭）+ 发送按钮 + 接收要约区 + 传输列表。
     *
     * 与信息面板同一套浮动机制（归一化锚点 + 夹取 + 吸边），因为它同样要能挪开让出画面。
     * 外壳用统一的 [FilePaneHost.sheetContainer]：同一个 App 的面板必须是同一种样子 ——
     * 改前这块是 `setBackgroundColor("#F0161B22")` 的直角方框，旁边那块控制面板是圆角，
     * 一眼就看得出是两次不同时期贴上去的。
     */
    fun buildSheet(): LinearLayout {
        val sheet = host.sheetContainer("文件", "关闭文件面板")
        val body = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(host.dp(12), host.dp(4), host.dp(12), host.dp(12))
        }
        // 面板里那种「占满一行、触摸高度固定」的按钮。四个按钮的 layoutParams 是同一段
        // 4 行代码，抄四遍之后 dup 门禁的余量被吃掉一截（2026-12-22 实测 headroom 191 → 142）。
        // 按钮的样子是一处决定，不该有第二份 —— 所以是局部函数，不是成员（成员会顶到
        // detekt 的 TooManyFunctions 阈值）。
        fun fullWidthButton(label: String, description: String, onClick: () -> Unit): TextView =
            host.barButton(label, onClick).apply {
                contentDescription = description
                layoutParams = LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, host.dp(UiPalette.TOUCH_DP),
                )
            }
        body.addView(
            fullWidthButton("发送文件…", "发送文件：打开系统文件选择器") { pickForSend() },
        )
        // 「从对侧接收」：远端那一侧要选哪个文件，只能在文件管理页里选（那里有远端的
        // 目录树）。所以这个入口就是"带着意图打开文件管理"，而不是另起一套选择器 ——
        // 两套选择器迟早对同一份远端列表给出不同的答案。
        body.addView(
            fullWidthButton("从对侧接收…", "从对侧接收：打开文件管理，选远端文件下载") {
                onOpenManager()
            },
        )
        body.addView(
            fullWidthButton("文件管理…", "打开文件管理：本机与被控端") { onOpenManager() },
        )
        // 「粘贴远端剪贴板」：状态行就在下面几行，看见有内容就得能把它拿过来。
        // 没有远端内容时按钮照样在（点了会说"远端剪贴板里没有可粘贴的内容"）—— 隐藏它
        // 会让用户以为这个功能不存在，而"为什么点了没反应"比"这里没有东西"更难解释。
        body.addView(
            fullWidthButton(
                "粘贴远端剪贴板",
                "粘贴远端剪贴板：把被控端剪贴板的内容拉到本机",
            ) { onPasteRemote() },
        )
        emptyHint = TextView(context).apply {
            text = "还没有传输。点上面的「发送文件…」选一份文件，发给对面的电脑。"
            textSize = 11f
            setTextColor(UiPalette.INK_MUTED_ARGB)
            setPadding(0, host.dp(8), 0, 0)
        }
        body.addView(emptyHint)
        // 文件通道状态：走的是独立连接还是会话内文件族，用户必须能看见 ——
        // 「传大文件时画面卡」的根因就是后者，而界面上没有任何一处说过这件事。
        channelNote = TextView(context).apply {
            text = ""
            textSize = 11f
            setTextColor(UiPalette.INK_MUTED_ARGB)
            setPadding(0, host.dp(4), 0, 0)
            visibility = View.GONE
        }
        body.addView(channelNote)
        // 面板建好之前就到的状态（公告与拨号结果都在会话开始那一刻）在这里补画。
        renderFileChannel(channelNoteText)
        offersContainer = LinearLayout(context).apply { orientation = LinearLayout.VERTICAL }
        body.addView(offersContainer)
        rowsContainer = LinearLayout(context).apply { orientation = LinearLayout.VERTICAL }
        body.addView(rowsContainer)
        sheet.addView(
            host.scrollBody(body),
            LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f),
        )
        panel = sheet
        return sheet
    }

    /**
     * 文件通道状态一行（连上 / 连不上 / 断了）。
     *
     * 为什么必须显示：文件通道连不上时功能**不会消失**（退回会话内文件族），于是
     * 「传大文件时画面卡」会重新出现，而界面上没有任何一处说过它退回去了。
     */
    fun renderFileChannel(text: String) {
        // 文本先落字段：控件是面板第一次被打开时才建的，那时公告与拨号结果早就定了。
        // 只写控件的话这行字**永远**写不进去（2026-12-22 真机：面板打开后既没有
        // 「已连接」也没有「已退回会话通道」）。控件在就当场画，不在就等 buildSheet 补画。
        channelNoteText = text
        val note = channelNote ?: return
        note.text = text
        note.visibility = if (text.isEmpty()) View.GONE else View.VISIBLE
    }

    /** 画一份新快照：行 / 要约 / 空提示 + 拒收说明，最后通知底栏与页面重算。 */
    fun render(next: FileTransferSnapshot) {
        snapshot = next
        fillTransferLists(rowsContainer, offersContainer, emptyHint, next)
        noteFileRejection(next)
        host.onFilePaneUpdated()
    }

    /** 把一份快照画进一组（行 / 要约 / 空提示）控件。 */
    private fun fillTransferLists(
        rows: LinearLayout?,
        offers: LinearLayout?,
        empty: TextView?,
        current: FileTransferSnapshot,
    ) {
        if (rows == null || offers == null) return
        rows.removeAllViews()
        for (row in current.rows) rows.addView(fileRowView(row))
        offers.removeAllViews()
        for (offer in current.offers) offers.addView(fileOfferView(offer))
        empty?.visibility =
            if (current.rows.isEmpty() && current.offers.isEmpty()) View.VISIBLE else View.GONE
    }

    /**
     * 对端拒收文件：把原因交给控制页，文件按钮当场变灰（COL-267 用例⑨）。
     *
     * 判据用 [FileTransferText] 自己那两句，而不是在这里另拼一份中文：两处各写一份，
     * 改了一处另一处就永远不命中，表现是「对端不支持文件」时按钮照旧可点 —— 而用户点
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

    /** 一行传输：文件名 / 进度 / 状态 / 取消。**失败的那一行留在面板上**，不静默消失。 */
    private fun fileRowView(row: TransferRow): View {
        val column = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(0, host.dp(6), 0, host.dp(6))
        }
        column.addView(
            TextView(context).apply {
                text = row.name
                textSize = 13f
                setTextColor(Color.parseColor("#E6EDF3"))
                isSingleLine = true
            },
        )
        column.addView(
            TextView(context).apply {
                text = FileTransferText.progress(
                    row.sentBytes, row.totalBytes, row.rateBytesPerSecond, row.etaMs,
                )
                textSize = 11f
                setTextColor(Color.parseColor("#8B949E"))
            },
        )
        column.addView(
            TextView(context).apply {
                text = FileTransferText.status(row)
                textSize = 11f
                // 失败/被拒是红，成功是绿，进行中是蓝：三种结局在面板上一眼分得开。
                setTextColor(
                    Color.parseColor(
                        when (row.stage) {
                            TransferStage.FAILED -> "#F85149"
                            TransferStage.CANCELLED -> "#D29922"
                            TransferStage.DONE -> "#3FB950"
                            else -> "#58A6FF"
                        },
                    ),
                )
            },
        )
        if (row.active && row.stage != TransferStage.HASHING) {
            // 暂停/继续只有独立文件通道支持（会话内文件族没有 file_task_control）。
            // 退回那条路时按钮不出现，而不是点了没反应。
            if (row.stage == TransferStage.SENDING) {
                if (row.paused) {
                    column.addView(
                        host.barButton("继续") { host.transferController()?.resume(row.id) }.apply {
                            contentDescription = "继续传输 " + row.name
                        },
                    )
                } else {
                    column.addView(
                        host.barButton("暂停") { host.transferController()?.pause(row.id) }.apply {
                            contentDescription = "暂停传输 " + row.name
                        },
                    )
                }
            }
            column.addView(
                host.barButton("取消发送") { host.transferController()?.cancel(row.id) }.apply {
                    contentDescription = "取消发送 " + row.name
                },
            )
        }
        if (row.stage == TransferStage.FAILED && row.retryable) {
            column.addView(
                host.barButton("重试") { host.transferController()?.retry(row.id) }.apply {
                    contentDescription = "重试发送 " + row.name
                },
            )
        }
        return column
    }

    /**
     * 一条接收要约：文件名与大小摆在按钮旁边，两个显式按钮。
     *
     * 「接收」在本版**如实回 Unsupported**：接收端的落盘实现是下一段的事，假装接受会让
     * 对端一直等一个永远不来的 chunk。按钮留着是因为面板结构这一轮就要定型；
     * "按下去会怎样"写在要约那一行里（用户 2026-12-18：合并进相邻说明，不单独成行）。
     */
    private fun fileOfferView(offer: IncomingOffer): View {
        val column = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(0, host.dp(6), 0, host.dp(6))
        }
        column.addView(
            TextView(context).apply {
                // 接收的限制并进这一行（用户 2026-12-18：合并进相邻说明，不单独成卡/成行）。
                text = FileTransferText.offer(offer.name, offer.size) + " · 本版只能发送，接收在下一版"
                textSize = 12f
                setTextColor(Color.parseColor("#E6EDF3"))
            },
        )
        val row = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, host.dp(4), 0, 0)
        }
        row.addView(
            host.barButton("接收") { host.transferController()?.decideOffer(offer.id, accept = true) }.apply {
                contentDescription = "接收 " + offer.name + "（本版暂不支持，会如实拒绝并说明原因）"
            },
            LinearLayout.LayoutParams(0, host.dp(UiPalette.TOUCH_DP), 1f),
        )
        row.addView(
            host.barButton("拒绝") { host.transferController()?.decideOffer(offer.id, accept = false) }.apply {
                contentDescription = "拒绝 " + offer.name + "（把原因回给对端）"
            },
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
