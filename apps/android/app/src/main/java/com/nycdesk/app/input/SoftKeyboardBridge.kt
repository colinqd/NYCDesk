package com.nycdesk.app.input

import android.text.Editable
import android.text.TextWatcher

/**
 * 软键盘桥接：把 EditText 的编辑动作翻译成协议发送。
 *
 * 职责刻意做到最薄：差异计算全在 [TextDiffPlanner]（纯逻辑，可 JVM 单测），
 * 本类只负责「拿 EditText 内容 → 问 planner → 转成两个发送回调」。
 *
 * # 为什么用 TextWatcher 而不是监听按键
 *
 * Android 软键盘的输入法组合（拼音候选）经 IME 直接改 EditText 内容，**不产生按键
 * 事件**。监听文本变化是唯一能拿到「用户最终选了什么字」的方式。
 *
 * # 为什么不整段重发
 *
 * 那会让远端变成「你」「你好」「你好世」这种叠加错乱。见 [TextDiffPlanner.plan]。
 */
class SoftKeyboardBridge(
    /** 发送一次按键 down/up。 */
    private val sendKey: (scanCode: Int, down: Boolean, modifiers: Int) -> Unit,
    /** 发送文本（replaceLen = 从已注入末尾删除的 UTF-16 码元数）。 */
    private val sendText: (text: String, replaceLen: Int) -> Unit,
    /**
     * 判断输入法是否处于「组合中」（拼音串未上屏）。
     *
     * 默认恒 false，只在生产侧注入真实判定（需要 `android.view.inputmethod`，
     * 在 JVM 单测里是桩，所以做成回调而不是内部实现）。
     */
    private val isComposing: (Editable?) -> Boolean = { false },
    /**
     * 当前粘滞锁存的修饰键扫描码（见 [ModifierState]）。
     *
     * 做成回调而不是构造时取一份快照：锁存状态随时会变（用户点一下 Ctrl 就变），
     * 快照会让「点了 Ctrl 之后打的字」仍然不带 Ctrl —— 组合键时灵时不灵最难查。
     */
    private val lockedModifiers: () -> Set<Int> = { emptySet() },
) : TextWatcher {

    /** 上一次看到的文本，作为差异基准（相对**远端已有内容**，不是本地积压内容）。 */
    private var previous: String = ""

    /** true 时忽略回调（程序化清空 EditText 用，避免把清空当成用户按了很多次退格）。 */
    private var muted: Boolean = false

    override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) = Unit

    override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) = Unit

    override fun afterTextChanged(editable: Editable?) {
        handle(editable?.toString() ?: "", isComposing(editable))
    }

    /**
     * 文本变化的唯一入口（从 [afterTextChanged] 抽出来，便于用纯字符串单测）。
     *
     * 抽出来的原因：`Editable` 在 JVM 单测里是桩实现，没法构造出带组合区间的对象。
     * 把「文本 + 是否组合中」压成两个参数后，组合抑制这段最容易出错的行为
     * （拼音漏发/重发）可以完全离线验证。
     *
     * @param current 当前 EditText 全文
     * @param composing 是否处于输入法组合态（拼音串尚未选词上屏）
     */
    fun handle(current: String, composing: Boolean) {
        if (muted) return
        // 组合中（拼音串、日文假名串还没选词上屏）：一个字符都不发，基准也不推进。
        // 若此时按差异发送，远端会先被写入 "nihao" 再被退格改成「你好」——用户会看到
        // 拼音在远端闪一下。不推进基准是刻意的：等组合结束，差异自动变成「整段最终
        // 文字」，一次发对。
        if (composing) return
        if (current == previous) return
        val actions = TextDiffPlanner.plan(previous, current, lockedModifiers())
        previous = current
        dispatch(actions)
    }

    private fun dispatch(actions: List<TextDiffPlanner.Action>) {
        for (action in actions) {
            when (action) {
                is TextDiffPlanner.Action.Key -> sendKey(action.scanCode, action.down, action.modifiers)
                is TextDiffPlanner.Action.Text -> sendText(action.text, action.replaceLen)
            }
        }
    }

    /**
     * 程序化清空 EditText 时静音，避免把「清空」误当成用户按了很多次退格。
     *
     * 同时重置基准：清空之后下一次输入的差异必须相对空串计算，否则会把旧内容
     * 当成「远端已有」而漏发。
     */
    fun <T> muted(block: () -> T): T {
        val was = muted
        muted = true
        try {
            return block()
        } finally {
            muted = was
            previous = ""
        }
    }
}
