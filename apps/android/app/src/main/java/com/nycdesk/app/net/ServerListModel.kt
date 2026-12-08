package com.nycdesk.app.net

/**
 * 「服务器」那一块该显示什么：连接页的一行 + 列表里的每一行。
 *
 * 为什么抽成纯函数：多台服务器能不能看见、任意一台删不删得掉，全在「这一行写什么、
 * 列表里有哪几行」这两个结论上。留在 Activity 里就只能靠模拟器点一遍，点不到的分支
 * （删非当前项、删当前项之后落到哪台、第 17 台被挤掉、建议值在不在表里）永远没人验。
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

    const val RENAME_TEXT = "改名"

    const val DELETE_TEXT = "删除"

    /** 建议值那一行的副标题：说清它为什么不在「已保存」里。 */
    const val SUGGESTED_HINT = "端点配置的建议值 · 还没保存"

    /**
     * 列表中的一行。
     *
     * [canDelete] / [canRename] 对每一台保存过的服务器都为真 —— 旧对话框只肯删「当前这台」，
     * 于是其余几台看得见、动不了；这里把「能不能动」变成每行自己的结论。
     * 建议值不是保存过的服务器，只能被保存，删/改名都无从谈起。
     */
    data class Row(
        val addr: String,
        val title: String,
        val subtitle: String,
        val isCurrent: Boolean,
        val canDelete: Boolean,
        val canRename: Boolean,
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
     * [now] 由调用方传入，纯函数不读系统时钟。
     */
    fun build(
        book: ServerBook.Book,
        suggested: ConnectCode.Server?,
        now: Long,
    ): Model {
        val selected = book.selectedServer()?.addr
        val suggestedSaved = suggested != null && book.servers.any { it.addr == suggested.addr }
        val saved = book.servers.mapIndexed { index, server ->
            Row(
                addr = server.addr,
                title = server.addr,
                subtitle = subtitle(
                    at = book.usedAt[server.addr],
                    now = now,
                    index = index,
                    current = server.addr == selected,
                ),
                isCurrent = server.addr == selected,
                canDelete = true,
                canRename = true,
                canSaveSuggested = false,
            )
        }
        val suggestion = if (suggested != null && !suggestedSaved) {
            Row(
                addr = suggested.addr,
                title = "${suggested.addr}（建议）",
                subtitle = SUGGESTED_HINT,
                isCurrent = selected == null,
                canDelete = false,
                canRename = false,
                canSaveSuggested = true,
            )
        } else {
            null
        }
        val effective = selected ?: suggested?.addr
        val header = when {
            saved.isEmpty() && suggestion == null -> EMPTY_TEXT
            saved.isEmpty() -> "${suggested!!.addr}（建议） · 点这里保存"
            effective == null -> "未选择 · ${saved.size} 台 ▾"
            else -> "$effective${if (effective == suggestion?.addr) "（建议）" else ""} · ${saved.size} 台 ▾"
        }
        return Model(
            items = listOfNotNull(suggestion) + saved,
            header = header,
            count = saved.size,
            empty = saved.isEmpty() && suggestion == null,
        )
    }

    /** 列表里的时间：有过时间戳就说「多久以前」，没有就退回到次序（表头 = 上次用的）。 */
    fun subtitle(at: Long?, now: Long, index: Int, current: Boolean): String {
        val recency = when {
            at != null -> ago(at, now)
            index == 0 -> "最近使用"
            else -> "最近使用次序 #${index + 1}"
        }
        return if (current) "当前使用 · $recency" else recency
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
