package com.nycdesk.app.view

import android.content.Context
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.AdapterView
import android.widget.BaseAdapter
import android.widget.LinearLayout
import android.widget.Spinner
import android.widget.TextView
import com.nycdesk.app.R

/**
 * 「下拉 + 添加/编辑/删除」的可复用组件（NYCD-186）：信令服务器与直连目标各用一次。
 *
 * 为什么不各写一份：两个区块的结构完全相同（一个选择器 + 三个动作），而各自写一遍的后果
 * 是「按钮高度不一致、禁用时有的变灰有的没变、灰了之后不说原因」——这三件事在两张卡上
 * 各犯一次，用户看到的是两套按钮。判据（有哪些项、能选哪个、按钮能不能按、为什么不能按）
 * 全在 `*ListModel` 里，这里只负责把结论摆出来。
 *
 * 用平台 [Spinner]（不新增依赖）：缺 pin 的项在弹出列表里灰显并带后缀，选中时由调用方
 * 用模型里那句拒绝文案回话，然后重新 [render] 把选择器拨回当前项。
 */
class DropdownPicker(
    ctx: Context,
    private val onPick: (Int) -> Unit,
    onAdd: () -> Unit,
    onEdit: () -> Unit,
    onDelete: () -> Unit,
) : LinearLayout(ctx) {

    /** 下拉里的一项：文字由模型给，[selectable] 决定灰显（能不能放进「当前」由模型判）。 */
    data class Item(val label: String, val selectable: Boolean)

    private val ui = Ui(ctx)
    private val adapter = OptionAdapter()
    private val spinner: Spinner
    private val hintView: TextView
    private val addButton: TextView
    private val editButton: TextView
    private val deleteButton: TextView

    /** 程序性 setSelection 与「同一位置的回调」都不该被当成用户选择。 */
    private var suppress = false
    private var lastRendered = -1

    init {
        orientation = VERTICAL
        spinner = Spinner(ctx).apply {
            background = ctx.getDrawable(R.drawable.bg_field)
            adapter = this@DropdownPicker.adapter
            minimumHeight = ui.px(R.dimen.nyc_touch)
            setPadding(ui.dp(8), 0, ui.dp(8), 0)
            isFocusable = true
            isClickable = true
            onItemSelectedListener = object : AdapterView.OnItemSelectedListener {
                override fun onItemSelected(parent: AdapterView<*>?, view: View?, position: Int, id: Long) {
                    if (suppress || position == lastRendered) return
                    lastRendered = position
                    onPick(position)
                }

                override fun onNothingSelected(parent: AdapterView<*>?) {}
            }
        }
        addView(
            spinner,
            LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT),
        )
        hintView = ui.hint("").apply { visibility = View.GONE }
        addView(hintView, LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))

        val actions = LinearLayout(ctx).apply {
            orientation = HORIZONTAL
            setPadding(0, ui.dp(6), 0, 0)
        }
        addButton = actionButton(ADD_TEXT, onAdd)
        editButton = actionButton(EDIT_TEXT, onEdit)
        deleteButton = actionButton(DELETE_TEXT, onDelete)
        for ((index, button) in listOf(addButton, editButton, deleteButton).withIndex()) {
            actions.addView(
                button,
                LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply {
                    if (index > 0) marginStart = ui.dp(6)
                },
            )
        }
        addView(actions, LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
    }

    /**
     * 摆一次：[items] 与 [selectedIndex] 来自 `*ListModel`，[editEnabled] / [deleteEnabled]
     * 同理；按钮不可用时必须变灰，原因写在 [hint] 里（模型给的那句话）。
     */
    fun render(
        items: List<Item>,
        selectedIndex: Int,
        hint: String,
        editEnabled: Boolean,
        deleteEnabled: Boolean,
    ) {
        adapter.update(items)
        val index = selectedIndex.coerceIn(0, (items.size - 1).coerceAtLeast(0))
        suppress = true
        spinner.setSelection(index)
        suppress = false
        lastRendered = index
        spinner.contentDescription = "下拉选择，当前 " + (items.getOrNull(index)?.label ?: "")
        hintView.text = hint
        hintView.visibility = if (hint.isEmpty()) View.GONE else View.VISIBLE
        setEnabled(editButton, editEnabled)
        setEnabled(deleteButton, deleteEnabled)
    }

    private fun setEnabled(button: TextView, enabled: Boolean) {
        button.isEnabled = enabled
        button.alpha = if (enabled) 1f else DISABLED_ALPHA
    }

    private fun actionButton(label: String, onClick: () -> Unit): TextView =
        ui.button(label, Ui.Kind.SECONDARY).apply {
            setOnClickListener { if (isEnabled) onClick() }
            isClickable = true
            isFocusable = true
            contentDescription = label
        }

    /** 灰显只改颜色/透明度，不改文字：缺 pin 的项仍然要能读出它是哪台、缺什么。 */
    private inner class OptionAdapter : BaseAdapter() {
        private var data: List<Item> = emptyList()

        fun update(items: List<Item>) {
            data = items
            notifyDataSetChanged()
        }

        override fun getCount(): Int = data.size

        override fun getItem(position: Int): Item = data[position]

        override fun getItemId(position: Int): Long = position.toLong()

        override fun getView(position: Int, convertView: View?, parent: ViewGroup?): View =
            row(position, convertView, parent, dropdown = false)

        override fun getDropDownView(position: Int, convertView: View?, parent: ViewGroup?): View =
            row(position, convertView, parent, dropdown = true)

        private fun row(position: Int, convertView: View?, parent: ViewGroup?, dropdown: Boolean): View {
            val text = convertView as? TextView ?: TextView(context).apply {
                setTextSize(
                    android.util.TypedValue.COMPLEX_UNIT_PX,
                    resources.getDimension(R.dimen.nyc_text_body),
                )
                gravity = Gravity.CENTER_VERTICAL
                maxLines = 1
                ellipsize = android.text.TextUtils.TruncateAt.END
            }
            val item = data[position]
            // 合上的选择器带一个箭头：bg_field 是普通圆角框，不带它就看不出这里能展开。
            text.text = if (dropdown) item.label else item.label + ARROW
            text.setTextColor(ui.color(if (item.selectable) R.color.nyc_text else R.color.nyc_text_weak))
            text.alpha = if (item.selectable) 1f else DISABLED_ALPHA
            text.setPadding(ui.dp(if (dropdown) 16 else 10), ui.dp(10), ui.dp(16), ui.dp(10))
            text.minHeight = ui.px(R.dimen.nyc_touch)
            // 只给弹出列表铺白底：合上的选择器要透出 bg_field 的输入框底色。
            text.setBackgroundColor(if (dropdown) ui.color(R.color.nyc_surface) else 0)
            return text
        }
    }

    private companion object {
        /** 0.5 在浅色底上接近「不可点」而仍然可读；再低就看不见是什么了。 */
        const val DISABLED_ALPHA = 0.5f

        /** 三个动作的标签：这是控件的形状，不跟着业务文案走（省略号留给对话框标题）。 */
        const val ADD_TEXT = "添加"
        const val EDIT_TEXT = "编辑"
        const val DELETE_TEXT = "删除"

        /** 合上的选择器后缀。 */
        const val ARROW = "  ▾"
    }
}
