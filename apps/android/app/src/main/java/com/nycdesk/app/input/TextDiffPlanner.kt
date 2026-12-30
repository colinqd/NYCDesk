package com.nycdesk.app.input

/**
 * 文本差异 → 发送动作的**纯逻辑**（不碰 Editable、不碰网络、不碰 View）。
 *
 * 抽出来的理由：Android 单元测试里 `Editable`/`SpannableStringBuilder` 是桩实现，
 * 通过 TextWatcher 测不了。把「该发什么」压成纯函数后，这段最容易出错的逻辑
 * （漏字、重发、顺序错乱）可以完全用 JVM 单测钉死；`KeyboardComposer` 只剩
 * 「按序投递、失败保留未发出的部分」这一层。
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
     *
     * [lockedModifiers] 是粘滞锁存（Ctrl/Alt）的扫描码集合，由 [ModifierState] 维护。
     * 锁存时每个字符都包一层 `修饰键 down → 字符 → 修饰键 up`，组合键才发得出去。
     */
    fun plan(previous: String, current: String, lockedModifiers: Set<Int> = emptySet()): List<Action> {
        if (previous == current) return emptyList()

        // 情况 1：纯删除。
        if (previous.startsWith(current)) {
            return List(previous.length - current.length) {
                backspace()
            }.flatten()
        }

        // 情况 2：纯追加。
        if (current.startsWith(previous)) {
            return emit(current.substring(previous.length), lockedModifiers)
        }

        // 情况 3：中间修改。删掉公共前缀之后的所有旧内容，再补发新的。
        val common = commonPrefixLength(previous, current)
        val removed = previous.length - common
        val actions = ArrayList<Action>()
        repeat(removed) { actions.addAll(backspace()) }
        actions.addAll(emit(current.substring(common), lockedModifiers))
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
     *
     * 锁存的修饰键逐个字符展开（[strokeActions]），不在这里「按一次管到底」：锁存期间
     * 用户可能随时断线，按住的修饰键会留在远端卡死；逐字符展开则每次击键都抬干净。
     */
    fun emit(added: String, lockedModifiers: Set<Int> = emptySet()): List<Action> {
        if (added.isEmpty()) return emptyList()
        val plan = ScanCodes.planForText(added)
        if (plan == null) {
            return listOf(Action.Text(added, 0))
        }
        val actions = ArrayList<Action>(plan.size * 4)
        for (stroke in plan) {
            actions.addAll(strokeActions(stroke.scanCode, lockedModifiers, stroke.shift))
        }
        return actions
    }

    /**
     * 把一段要走文本通道的文字按 [KeyboardComposer.TEXT_FRAME_MAX_UNITS] 切成多条文本动作。
     *
     * 宿主 `WinInput::Text` 单条超过 4096 UTF-16 码元会整条丢弃（`kMaxCodeUnits`），长粘贴
     * 扛在一帧上就会静默丢字；这里按 256 码元分帧连续发，只有第一块保留原 [replaceLen]
     * （回改只对已注入文本的末尾生效一次），后续一律纯追加；段界不切 UTF-16 代理对。
     */
    fun textActions(text: String, replaceLen: Int = 0): List<Action.Text> {
        if (text.length <= KeyboardComposer.TEXT_FRAME_MAX_UNITS) {
            return listOf(Action.Text(text, replaceLen))
        }
        val actions = ArrayList<Action.Text>()
        var begin = 0
        var first = true
        while (begin < text.length) {
            var end = minOf(begin + KeyboardComposer.TEXT_FRAME_MAX_UNITS, text.length)
            if (end < text.length && Character.isHighSurrogate(text[end - 1])) end -= 1
            actions.add(Action.Text(text.substring(begin, end), if (first) replaceLen else 0))
            first = false
            begin = end
        }
        return actions
    }

    /**
     * 一次击键的完整动作序列：锁存修饰键按固定顺序 down → 键本身 down/up → 修饰键逆序 up。
     *
     * 每条动作携带的 `modifiers` 是**该动作之后**的修饰键位掩码。远端按这个掩码把修饰键
     * 同步成声明的状态（见 `native/win_media/input_win.cpp` 的 `SyncModifier`），所以掩码
     * 必须逐条递减：up 事件还带着刚抬起的位，远端会认为它仍然按着，下一组组合键就失灵。
     *
     * [needsShift] 为 true 且 Shift 不在锁存集合里时补一个 Shift —— 已经锁存 Shift 就不能
     * 再补，否则同一次击键会多出一对 Shift up，把锁存状态按掉。
     *
     * 特殊键（Esc/Tab/方向键）走同一条展开，所以「Ctrl 锁存时敲 Esc」天然是 Ctrl+Esc。
     */
    fun strokeActions(
        scanCode: Int,
        lockedModifiers: Set<Int> = emptySet(),
        needsShift: Boolean = false,
    ): List<Action.Key> {
        val held = ModifierState.ordered(lockedModifiers).toMutableList()
        if (needsShift && !held.contains(ScanCodes.LEFT_SHIFT)) {
            held.add(ScanCodes.LEFT_SHIFT)
        }
        val actions = ArrayList<Action.Key>(held.size * 2 + 2)
        var mask = 0
        for (modifier in held) {
            mask = mask or ModifierState.bitFor(modifier)
            actions.add(Action.Key(modifier, down = true, modifiers = mask))
        }
        actions.add(Action.Key(scanCode, down = true, modifiers = mask))
        actions.add(Action.Key(scanCode, down = false, modifiers = mask))
        for (index in held.indices.reversed()) {
            mask = mask and ModifierState.bitFor(held[index]).inv()
            actions.add(Action.Key(held[index], down = false, modifiers = mask))
        }
        return actions
    }

    /**
     * 退格**不带**锁存修饰键。
     *
     * 这里的退格是「本地文本变了、远端要跟着删」的镜像动作，不是用户按下的退格键。
     * 带上 Ctrl 会变成 Ctrl+Backspace（远端删一个词），本地只删了一个字符，两边立刻错位。
     * 用户真想发 Ctrl+Backspace，走特殊键那一排，那是显式击键。
     */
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
