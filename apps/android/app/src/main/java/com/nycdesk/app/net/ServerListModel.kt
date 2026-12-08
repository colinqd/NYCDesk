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

    // ---- 下拉（NYCD-186：主控页从「可折叠行列表」改成「下拉 + 添加/编辑/删除」） ----

    /** 表里有东西但没选中时，下拉的第一行：不可选，只把「现在没有服务器」说出来。 */
    const val UNSELECTED_TEXT = "未选择 · 点这里选一台"

    /** 三个动作里「添加」的标签；编辑/删除的标签由控件自己给（[com.nycdesk.app.view.DropdownPicker]）。 */
    const val ADD_BUTTON_TEXT = "添加"

    /** 条目上的身份状态（两页共用同一句话，界面不另写）。 */
    const val PIN_FIXED_TEXT = "已固定服务端身份"
    /**
     * 条目上没有身份时的状态词。
     *
     * 从「缺 pin，不能使用」改成「未确认身份」：pin 输入框已经不在新增路径上了，
     * 用户看到「缺 pin」只会问「哪来的 pin」；而「首次连接确认」正是把它变成可用的那条路。
     */
    const val PIN_MISSING_TEXT = "未确认身份"

    /** 未确认的条目在列表上补的那半句：说明它不是永久不可用，而是连的时候先确认。 */
    const val CONFIRM_ON_CONNECT = "连接时确认"

    /**
     * 下拉中的一项。[placeholder] 是说明行，不是服务器：不能选、不能编辑删除。
     *
     * 未确认身份的那些**仍然可选**（NYCD-186 修复批次）：选中它只是把「当前用哪台」指过去；
     * 真正拦住的是连接这一步 —— 没有确认过身份就不会建会话（`ServerPinPolicy` + `SignalingTrust.Tofu`）。
     * 若在这里就禁用，用户永远走不到「首次连接确认」那条路。
     */
    data class Option(
        val label: String,
        val addr: String,
        val confirmed: Boolean,
        val isCurrent: Boolean,
        val suggested: Boolean,
        val placeholder: Boolean = false,
    )

    /**
     * 编辑/删除的可用性；不可用时 [editReason] 就是要跟着说明显示的那句话。
     *
     * [deleteIsIgnore] 为真表示「删除」作用在**未保存的建议值**上：它不是从表里删一条，
     * 而是记住「这个地址的建议值被忽略了」（用户在 `.217` 上说「删除无法删掉默认服务器」，
     * 因为那条压根不在表里）。界面不用再判一次该走哪条路。
     */
    data class Buttons(
        val editEnabled: Boolean,
        val editReason: String?,
        val deleteEnabled: Boolean,
        val deleteReason: String?,
        val deleteIsIgnore: Boolean = false,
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
                    if (!pinned) append(" · ").append(PIN_MISSING_TEXT).append("（").append(CONFIRM_ON_CONNECT).append("）")
                },
                addr = server.addr,
                confirmed = pinned,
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
                        if (!pinned) append(" · ").append(PIN_MISSING_TEXT).append("（").append(CONFIRM_ON_CONNECT).append("）")
                    },
                    addr = candidate.addr,
                    confirmed = pinned,
                    isCurrent = selected == null,
                    suggested = true,
                )
            }
        val live = listOfNotNull(suggestion) + saved
        val current = live.firstOrNull { it.isCurrent }
        val options = when {
            live.isEmpty() -> listOf(
                Option(EMPTY_TEXT, "", confirmed = false, isCurrent = true, suggested = false, placeholder = true),
            )
            current == null -> listOf(
                Option(UNSELECTED_TEXT, "", confirmed = false, isCurrent = true, suggested = false, placeholder = true),
            ) + live
            else -> live
        }
        val selectedIndex = options.indexOfFirst { it.isCurrent }.coerceAtLeast(0)
        val savedCurrent = book.selectedServer()
        val suggestionCurrent = suggestion?.isCurrent == true
        // 建议值不在表里，编辑无从谈起；删除对它是「忽略」（否则用户永远删不掉那条默认值）。
        val editEnabled = savedCurrent != null
        val deleteEnabled = savedCurrent != null || suggestionCurrent
        val reason = when {
            savedCurrent != null -> null
            // 建议值算当前：它自己就是「为什么按钮是灰的」那个答案，要排在「表空」之前。
            suggestionCurrent -> "当前是建议值（还没保存），先点「$ADD_BUTTON_TEXT」存进列表"
            book.servers.isEmpty() -> "先点「$ADD_BUTTON_TEXT」存一台服务器"
            else -> "先在下拉里选一台已保存的服务器"
        }
        val deleteReason = when {
            deleteEnabled -> null
            book.servers.isEmpty() -> "先点「$ADD_BUTTON_TEXT」存一台服务器"
            else -> "先在下拉里选一台已保存的服务器"
        }
        val currentUnconfirmed = current != null && !current.confirmed
        val hint = when {
            live.isEmpty() -> "$EMPTY_TEXT · 地址可以随便保存，身份在第一次连接时确认"
            currentUnconfirmed ->
                "已保存 ${saved.size} 台 · 这台$PIN_MISSING_TEXT：$CONFIRM_ON_CONNECT，确认后自动记住" +
                    if (suggestionCurrent) " · 删除 = 忽略这条建议值" else ""
            suggestionCurrent ->
                "已保存 ${saved.size} 台 · 当前是（建议）值，不在列表里 · 删除 = 忽略它"
            !editEnabled -> "已保存 ${saved.size} 台 · $reason"
            else -> "已保存 ${saved.size} 台 · 连一台没见过身份的新服务器时会先弹一次确认"
        }
        return Dropdown(
            label = options[selectedIndex].label,
            options = options,
            selectedIndex = selectedIndex,
            hint = hint,
            buttons = Buttons(
                editEnabled = editEnabled,
                editReason = reason,
                deleteEnabled = deleteEnabled,
                deleteReason = deleteReason,
                deleteIsIgnore = suggestionCurrent,
            ),
            empty = live.isEmpty(),
        )
    }

    /**
     * 端点配置给的建议值 → 这个地址**还没有被忽略**时才留着（否则 null）。
     *
     * 忽略状态按地址记：换了一份端点配置（另一个地址）时，新建议值照常出现；同一个地址被忽略过
     * 就一直是空表 —— 这正是「删除」对建议值要能做到的事。
     */
    fun visibleSuggestion(suggested: ConnectCode.Server?, ignoredAddr: String?): ConnectCode.Server? =
        suggested?.takeIf { ignoredAddr == null || it.addr != ignoredAddr }

    fun pinState(pinned: Boolean): String = if (pinned) PIN_FIXED_TEXT else PIN_MISSING_TEXT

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
