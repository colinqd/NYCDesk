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

    /**
     * 没有 pin 的那台不能使用时给用户的那句话：说清缺什么、后果是什么。
     *
     * 措辞与桌面端统一（Captain 2026-12-08 定稿）：三端同一句，谁都不许各写一套。
     */
    const val PIN_MISSING_REFUSAL = "这台服务器没有 pin，无法校验服务端身份，不能使用"

    // ---- 下拉（NYCD-186：主控页从「可折叠行列表」改成「下拉 + 添加/编辑/删除」） ----

    /** 表里有东西但没选中时，下拉的第一行：不可选，只把「现在没有服务器」说出来。 */
    const val UNSELECTED_TEXT = "未选择 · 点这里选一台"

    /** 三个动作里「添加」的标签；编辑/删除的标签由控件自己给（[com.nycdesk.app.view.DropdownPicker]）。 */
    const val ADD_BUTTON_TEXT = "添加"

    /** 条目上的身份状态（两页共用同一句话，界面不另写）。 */
    const val PIN_FIXED_TEXT = "已固定服务端身份"
    const val PIN_MISSING_TEXT = "缺 pin，不能使用"

    /** 下拉中的一项。[placeholder] 是说明行，不是服务器：不能选、不能编辑删除。 */
    data class Option(
        val label: String,
        val addr: String,
        val canSelect: Boolean,
        val isCurrent: Boolean,
        val suggested: Boolean,
        val placeholder: Boolean = false,
    )

    /** 编辑/删除的可用性；不可用时 [editReason] 就是要跟着说明显示的那句话。 */
    data class Buttons(
        val editEnabled: Boolean,
        val editReason: String?,
        val deleteEnabled: Boolean,
        val deleteReason: String?,
    )

    /**
     * 一次渲染的全部结论。
     *
     * [label] 是下拉合上时显示的那一行，[selectedIndex] 指向 [options] 里的它。
     * [hint] 一行说清「保存了几台、能不能选、按钮为什么是灰的」——把原因放在控件下面，
     * 比在按钮上挂一个长按提示更可能被看到。
     */
    data class Dropdown(
        val label: String,
        val options: List<Option>,
        val selectedIndex: Int,
        val hint: String,
        val buttons: Buttons,
        val empty: Boolean,
    )

    /**
     * 主控页信令分段的下拉结论。
     *
     * 判据与 [build] 一致（缺 pin 的项可见不可选、建议值算当前、当前项只有一台），
     * 只是形状换成了「一项一行」。界面不再做任何判断：选项文字、哪项可点、按钮能不能按，
     * 全部从这里取。
     */
    fun dropdown(
        book: ServerBook.Book,
        suggested: ConnectCode.Server?,
        pinFor: (String) -> String?,
    ): Dropdown {
        val selected = book.selectedServer()?.addr
        val saved = book.servers.map { server ->
            val pinned = pinFor(server.addr) != null
            Option(
                label = buildString {
                    append(server.title)
                    if (server.title != server.addr) append(" · ").append(server.addr)
                    if (!pinned) append(" · ").append(PIN_MISSING_TEXT)
                },
                addr = server.addr,
                canSelect = pinned,
                isCurrent = server.addr == selected,
                suggested = false,
            )
        }
        val suggestion = suggested
            ?.takeIf { candidate -> book.servers.none { it.addr == candidate.addr } }
            ?.let { candidate ->
                val pinned = pinFor(candidate.addr) != null
                Option(
                    label = buildString {
                        append(candidate.addr).append("（建议）")
                        if (!pinned) append(" · ").append(PIN_MISSING_TEXT)
                    },
                    addr = candidate.addr,
                    canSelect = pinned,
                    isCurrent = selected == null,
                    suggested = true,
                )
            }
        val live = listOfNotNull(suggestion) + saved
        val current = live.firstOrNull { it.isCurrent }
        val options = when {
            live.isEmpty() -> listOf(
                Option(EMPTY_TEXT, "", canSelect = false, isCurrent = true, suggested = false, placeholder = true),
            )
            current == null -> listOf(
                Option(UNSELECTED_TEXT, "", canSelect = false, isCurrent = true, suggested = false, placeholder = true),
            ) + live
            else -> live
        }
        val selectedIndex = options.indexOfFirst { it.isCurrent }.coerceAtLeast(0)
        val savedCurrent = book.selectedServer()
        val editEnabled = savedCurrent != null
        val reason = when {
            savedCurrent != null -> null
            // 建议值算当前：它自己就是「为什么按钮是灰的」那个答案，要排在「表空」之前。
            suggestion?.isCurrent == true -> "当前是建议值（还没保存），先点「$ADD_BUTTON_TEXT」存进列表"
            book.servers.isEmpty() -> "先点「$ADD_BUTTON_TEXT」存一台服务器"
            else -> "先在下拉里选一台已保存的服务器"
        }
        val hint = when {
            live.isEmpty() -> "$EMPTY_TEXT · 缺 pin 的服务器可以保存，但不能选中使用"
            current != null && !current.canSelect -> "$PIN_MISSING_REFUSAL · 已保存 ${saved.size} 台"
            suggestion?.isCurrent == true ->
                "已保存 ${saved.size} 台 · 当前是（建议）值，还没保存 · 先点「$ADD_BUTTON_TEXT」存进列表"
            !editEnabled -> "已保存 ${saved.size} 台 · $reason"
            else -> "已保存 ${saved.size} 台 · 缺 pin 的服务器不能选中使用"
        }
        return Dropdown(
            label = options[selectedIndex].label,
            options = options,
            selectedIndex = selectedIndex,
            hint = hint,
            buttons = Buttons(editEnabled, reason, editEnabled, reason),
            empty = live.isEmpty(),
        )
    }

    fun pinState(pinned: Boolean): String = if (pinned) PIN_FIXED_TEXT else PIN_MISSING_TEXT

    /**
     * 这台地址现在能不能被选中使用；不能时给出要显示给用户的那句话。
     *
     * 判据只有这一处：下拉里的灰显、点击被拒、按下连接前的拒绝，全部问它。
     * [addressPinned] 回答「这个地址有没有可信身份」（条目自带或签名 manifest 给的）。
     */
    fun refusal(addressPinned: Boolean): String? = if (addressPinned) null else PIN_MISSING_REFUSAL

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
