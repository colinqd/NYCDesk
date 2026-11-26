package com.nycdesk.app.input

/**
 * 文本差异 → 发送动作的**纯逻辑**（不碰 Editable、不碰网络、不碰 View）。
 *
 * 抽出来的理由：Android 单元测试里 `Editable`/`SpannableStringBuilder` 是桩实现，
 * 通过 TextWatcher 测不了。把「该发什么」压成纯函数后，这段最容易出错的逻辑
 * （漏字、重发、顺序错乱）可以完全用 JVM 单测钉死；[SoftKeyboardBridge] 只剩
 * 「把动作转成网络调用」这一层无逻辑的翻译。
 */
object TextDiffPlanner {

    /** 一个发送动作：按键或文本。 */
    sealed class Action {
        /** 按键 down/up（已含 Shift 组合展开后的顺序）。 */
        data class Key(val scanCode: Int, val down: Boolean, val modifiers: Int = 0) : Action()

        /** 文本注入；replaceLen = 从已注入文本末尾删除的 UTF-16 码元数。 */
        data class Text(val text: String, val replaceLen: Int = 0) : Action()
    }

    /**
     * 计算把 [previous] 变成 [current] 需要的动作序列。
     *
     * 三种情况：
     *   1. 纯删除（current 是 previous 前缀）→ N 次退格；
     *   2. 纯追加 → 只发新增部分（ASCII 走按键、含非 ASCII 整段走文本）；
     *   3. 中间修改 → 删尾部后补发。
     *
     * 为什么不用 `replace_len` 表达删除：那是**文本通道**的字段，只作用于已注入的
     * 文本。若被删的是走按键通道输入的 ASCII，用 replace_len 会让远端去删一段它
     * 认为不存在的文本。退格键对两种来源都有效。
     */
    fun plan(previous: String, current: String): List<Action> {
        if (previous == current) return emptyList()

        // 情况 1：纯删除。
        if (previous.startsWith(current)) {
            return List(previous.length - current.length) {
                backspace()
            }.flatten()
        }

        // 情况 2：纯追加。
        if (current.startsWith(previous)) {
            return emit(current.substring(previous.length))
        }

        // 情况 3：中间修改。删掉公共前缀之后的所有旧内容，再补发新的。
        val common = commonPrefixLength(previous, current)
        val removed = previous.length - common
        val actions = ArrayList<Action>()
        repeat(removed) { actions.addAll(backspace()) }
        actions.addAll(emit(current.substring(common)))
        return actions
    }

    /**
     * 把一段新增文本转成动作。
     *
     * ASCII 全部能由键盘产生 → 走按键通道（远端应用才能识别快捷键与自动缩进）。
     * 含任何非 ASCII（中文/emoji）→ **整段**走文本通道。
     *
     * 为什么不做「ASCII 走按键、中文走文本」的混发：两条通道投递粒度不同
     * （按键逐条、文本整段），混发会让字符顺序错乱。整段走文本，顺序天然正确。
     */
    fun emit(added: String): List<Action> {
        if (added.isEmpty()) return emptyList()
        val plan = ScanCodes.planForText(added)
        if (plan == null) {
            return listOf(Action.Text(added, 0))
        }
        val actions = ArrayList<Action>(plan.size * 2)
        for (stroke in plan) {
            if (stroke.shift) {
                // Shift 必须真的按下再抬起：只发扫描码不带修饰，远端收到的是小写。
                actions.add(Action.Key(ScanCodes.LEFT_SHIFT, true))
                actions.add(Action.Key(stroke.scanCode, true))
                actions.add(Action.Key(stroke.scanCode, false))
                actions.add(Action.Key(ScanCodes.LEFT_SHIFT, false))
            } else {
                actions.add(Action.Key(stroke.scanCode, true))
                actions.add(Action.Key(stroke.scanCode, false))
            }
        }
        return actions
    }

    private fun backspace(): List<Action> = listOf(
        Action.Key(ScanCodes.BACKSPACE, true),
        Action.Key(ScanCodes.BACKSPACE, false),
    )

    fun commonPrefixLength(a: String, b: String): Int {
        val limit = minOf(a.length, b.length)
        var i = 0
        while (i < limit && a[i] == b[i]) i++
        return i
    }
}
