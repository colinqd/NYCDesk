package com.nycdesk.app.net

/**
 * 「服务器」那一块该显示什么：连接页的一行 + 列表里的每一行。
 *
 * 为什么抽成纯函数：多台服务器能不能看见、任意一台删不删得掉、**哪一台能选**，全在
 * 「这一行写什么、列表里有哪几行」这两个结论上。留在 Activity 里就只能靠模拟器点一遍，
 * 点不到的分支（删非当前项、删当前项之后落到哪台、第 17 台被挤掉、缺 pin 的那台）永远没人验。
 * 界面只执行这里给出的结论。
 *
 * 零 `android.*`，JVM 单测直接跑。
 */
object ServerListModel {

    /** 表空且没有建议值时的按钮文案：必须是一个能照做的动作，不是一块空白的按钮。 */
    const val EMPTY_TEXT = "还没有保存的服务器 —— 点这里添加"

    const val ADD_TEXT = "＋ 添加服务器…"

    /** 建议值还没入库时，行内那一颗按钮。 */
    const val SAVE_TEXT = "保存这台"

    const val EDIT_TEXT = "编辑"

    const val DELETE_TEXT = "删除"

    /** 建议值那一行的副标题：说清它为什么不在「已保存」里。 */
    const val SUGGESTED_HINT = "端点配置的建议值 · 还没保存"

    /** 行上的身份状态（两页共用同一句话，界面不另写）。 */
    const val PIN_FIXED_TEXT = "已固定服务端身份"
    const val PIN_MISSING_TEXT = "缺 pin，不能使用"

    /**
     * 没有 pin 的那台不能使用时给用户的那句话：说清缺什么、后果是什么。
     *
     * 措辞与桌面端统一（Captain 2026-12-08 定稿）：三端同一句，谁都不许各写一套。
     */
    const val PIN_MISSING_REFUSAL = "这台服务器没有 pin，无法校验服务端身份，不能使用"

    /**
     * 列表中的一行。
     *
     * [canDelete] / [canEdit] 对每一台保存过的服务器都为真 —— 旧对话框只肯删「当前这台」，
     * 于是其余几台看得见、动不了；这里把「能不能动」变成每行自己的结论。
     * 建议值不是保存过的服务器，只能被保存，删/编辑都无从谈起。
     *
     * [canSelect] 只由 pin 决定（[pinState]）：没有身份就没法校验对端，选中它只会在握手时
     * 变成一条看不懂的失败。
     */
    data class Row(
        val addr: String,
        val title: String,
        val subtitle: String,
        val pinState: String,
        val isCurrent: Boolean,
        val canSelect: Boolean,
        val canDelete: Boolean,
        val canEdit: Boolean,
        val canSaveSuggested: Boolean,
    )

    /**
     * 一次渲染的全部结论。
     *
     * [items] 是列表里从上到下的行（建议值排最前，它才是当前生效的那台）；
     * [count] 只数**保存过**的服务器，建议值不计入；[empty] 表示连建议值都没有。
     */
    data class Model(
        val items: List<Row>,
        val header: String,
        val count: Int,
        val empty: Boolean,
    )

    /**
     * [suggested] 是端点配置给的建议值（可能为 null，也可能已经在表里）；
     * [pinFor] 回答「这个地址的可信身份是什么」——条目自带的 pin，或签名 manifest 为**这个地址**
     * 签的那条（调用方给，模型不碰信任层）；[now] 由调用方传入，纯函数不读系统时钟。
     */
    fun build(
        book: ServerBook.Book,
        suggested: ConnectCode.Server?,
        pinFor: (String) -> String?,
        now: Long,
    ): Model {
        val selected = book.selectedServer()?.addr
        val pinned = book.servers.associate { it.addr to (pinFor(it.addr) != null) }
        val suggestedSaved = suggested != null && book.servers.any { it.addr == suggested.addr }
        val saved = book.servers.mapIndexed { index, server ->
            val pinState = pinState(pinned[server.addr] == true)
            Row(
                addr = server.addr,
                title = server.title,
                subtitle = subtitle(
                    addr = server.addr,
                    pinState = pinState,
                    at = server.lastUsed.takeIf { it > 0L },
                    now = now,
                    index = index,
                    current = server.addr == selected,
                ),
                pinState = pinState,
                isCurrent = server.addr == selected,
                canSelect = pinned[server.addr] == true,
                canDelete = true,
                canEdit = true,
                canSaveSuggested = false,
            )
        }
        val suggestion = if (suggested != null && !suggestedSaved) {
            val state = pinState(pinFor(suggested.addr) != null)
            Row(
                addr = suggested.addr,
                title = "${suggested.addr}（建议）",
                subtitle = "$SUGGESTED_HINT · $state",
                pinState = state,
                isCurrent = selected == null,
                canSelect = state == PIN_FIXED_TEXT,
                canDelete = false,
                canEdit = false,
                canSaveSuggested = true,
            )
        } else {
            null
        }
        val effectiveRow = saved.firstOrNull { it.isCurrent } ?: suggestion
        val header = when {
            saved.isEmpty() && suggestion == null -> EMPTY_TEXT
            saved.isEmpty() -> "${suggested!!.addr}（建议） · 点这里保存"
            effectiveRow == null -> "未选择 · ${saved.size} 台 ▾"
            effectiveRow.canSelect ->
                "${effectiveRow.title}${if (effectiveRow === suggestion) "（建议）" else ""} · ${saved.size} 台 ▾"
            // 当前指向一台没有身份的服务器：顶栏就必须说，否则用户只会在按下连接时撞一次错。
            else -> "$PIN_MISSING_TEXT · ${effectiveRow.title} · ${saved.size} 台 ▾"
        }
        return Model(
            items = listOfNotNull(suggestion) + saved,
            header = header,
            count = saved.size,
            empty = saved.isEmpty() && suggestion == null,
        )
    }

    fun pinState(pinned: Boolean): String = if (pinned) PIN_FIXED_TEXT else PIN_MISSING_TEXT

    /**
     * 这台地址现在能不能被选中使用；不能时给出要显示给用户的那句话。
     *
     * 判据只有这一处：行上的「缺 pin，不能使用」、点击被拒、按下连接前的拒绝，全部问它。
     * [addressPinned] 回答「这个地址有没有可信身份」（条目自带或签名 manifest 给的）。
     */
    fun refusal(addressPinned: Boolean): String? = if (addressPinned) null else PIN_MISSING_REFUSAL

    /** 列表里的副标题：地址 + 身份状态 + 多久以前用过（三样合起来才够认出一台服务器）。 */
    fun subtitle(addr: String, pinState: String, at: Long?, now: Long, index: Int, current: Boolean): String {
        val recency = when {
            at != null -> ago(at, now)
            index == 0 -> "最近使用"
            else -> "最近使用次序 #${index + 1}"
        }
        return "$addr · $pinState · ${if (current) "当前使用 · $recency" else recency}"
    }

    /**
     * 相对时间。只给一个粗粒度就够：用户要判断的是「这台是不是我上次用的」，
     * 精确到秒既没用又会让同一屏在两秒后变样。
     */
    fun ago(at: Long, now: Long): String {
        val delta = now - at
        return when {
            delta < MINUTE -> "刚刚"
            delta < HOUR -> "${delta / MINUTE} 分钟前"
            delta < DAY -> "${delta / HOUR} 小时前"
            delta < MONTH -> "${delta / DAY} 天前"
            else -> "很久以前"
        }
    }

    private const val MINUTE = 60_000L
    private const val HOUR = 60 * MINUTE
    private const val DAY = 24 * HOUR
    private const val MONTH = 30 * DAY
}
