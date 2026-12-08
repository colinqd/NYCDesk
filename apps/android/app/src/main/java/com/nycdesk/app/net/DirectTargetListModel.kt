package com.nycdesk.app.net

/**
 * 直连目标下拉该显示什么、选中哪一项、三个按钮能不能按。
 *
 * 为什么是纯函数：下拉里能看见几台、删掉当前那台落到哪、没有选中时编辑/删除为什么是灰的，
 * 全在「这一项写什么、按钮给不给」这两个结论上。留在 Activity 里就只能靠模拟器点一遍，
 * 而「表空」「选中项被删」「没选中」这些分支恰恰最难点到。界面只执行这里给出的结论。
 *
 * 零 `android.*`，JVM 单测直接跑。
 */
object DirectTargetListModel {

    /** 表空时的占位行：必须是一个能照做的动作，而不是一块空白。 */
    const val EMPTY_TEXT = "还没有保存的被控端 —— 点「添加」"

    /** 表里有东西但没选中时，下拉的第一行。它不可选，只是把「现在没有目标」说出来。 */
    const val UNSELECTED_TEXT = "未选择 · 点这里选一台"

    const val ADD_TEXT = "添加"
    const val EDIT_TEXT = "编辑"
    const val DELETE_TEXT = "删除"

    /** 没有可编辑/可删除的对象时给用户的原因（必须能照做）。 */
    const val NEED_SELECTED = "先在下拉里选一台已保存的被控端"
    const val NEED_SAVED = "先点「添加」存一台被控端"

    /**
     * 下拉中的一项。
     *
     * [placeholder] 表示它是「还没有/还没选」的说明行，不是一台被控端：不能选，也不能编辑删除。
     * 直连目标没有 pin 这一层身份，所以这里的选项**没有**「能不能选」的第二判据 ——
     * 身份由 `DirectPinStore` 在连接时校验，不在这个模型里。
     */
    data class Option(
        val label: String,
        val addr: String,
        val isCurrent: Boolean,
        val placeholder: Boolean,
    )

    /** 添加/编辑/删除三个按钮的可用性；不可用时 [editReason] / [deleteReason] 就是要显示的那句话。 */
    data class Buttons(
        val editEnabled: Boolean,
        val editReason: String?,
        val deleteEnabled: Boolean,
        val deleteReason: String?,
    )

    /**
     * 一次渲染的全部结论。
     *
     * [selectedIndex] 指向 [options] 里的当前项（下拉合上时显示的就是它）。
     * [empty] 表示一台目标都没存过（此时只有占位行）。
     */
    data class Model(
        val options: List<Option>,
        val selectedIndex: Int,
        val hint: String,
        val buttons: Buttons,
        val empty: Boolean,
    )

    /**
     * 一次渲染的全部结论。
     *
     * 不接时钟：直连目标只有「有没有、哪台是当前」，时间与它无关（连过多久由连接历史说）。
     */
    fun build(book: DirectTargetBook.Book): Model {
        val saved = book.targets.map { target ->
            Option(
                label = if (target.name.isNullOrBlank()) target.addr else "${target.name} · ${target.addr}",
                addr = target.addr,
                isCurrent = target.addr == book.selected,
                placeholder = false,
            )
        }
        val current = saved.firstOrNull { it.isCurrent }
        val options = when {
            saved.isEmpty() -> listOf(Option(EMPTY_TEXT, "", isCurrent = true, placeholder = true))
            current == null -> listOf(Option(UNSELECTED_TEXT, "", isCurrent = true, placeholder = true)) + saved
            else -> saved
        }
        val selectedIndex = options.indexOfFirst { it.isCurrent }.coerceAtLeast(0)
        val selectableCurrent = current != null
        val buttons = Buttons(
            editEnabled = selectableCurrent,
            editReason = if (selectableCurrent) null else if (saved.isEmpty()) NEED_SAVED else NEED_SELECTED,
            deleteEnabled = selectableCurrent,
            deleteReason = if (selectableCurrent) null else if (saved.isEmpty()) NEED_SAVED else NEED_SELECTED,
        )
        val hint = when {
            saved.isEmpty() -> "点下面的「$ADD_TEXT」保存一台被控端；连上一次之后也会自动记进来"
            !selectableCurrent -> "已保存 ${saved.size} 台 · $NEED_SELECTED"
            else -> "已保存 ${saved.size} 台 · 选中会填入下面的地址与端口"
        }
        return Model(
            options = options,
            selectedIndex = selectedIndex,
            hint = hint,
            buttons = buttons,
            empty = saved.isEmpty(),
        )
    }
}
