package com.nycdesk.app.input

/**
 * 键盘面板的本地草稿与「发送」结局。纯 Kotlin，零 `android.*` 依赖。
 *
 * 「编辑期不发任何东西」是结构上的事实：唯一的发送入口是 [send]，[edit] 只改一串字符串。
 * （改前每次文本变化都由 `SoftKeyboardBridge` 当场发给远端，回车被单行 IME 当 action 吞掉。）
 *
 * 换行不特殊处理：`'\n'` 在 [ScanCodes] 里本来就映射到 ENTER，与 `TextDiffPlanner` 同一口径；
 * 另写一条「按行切、行间补 Enter」就会得到第二套换行语义。含非 ASCII 的文本整段走文本通道
 * （混发会让字符顺序错乱）。
 *
 * 失败时只保留**没发出去的部分**：留着整段会重发前半段，清空则是静默丢字。
 */
class KeyboardComposer {

    /** 一段可独立投递的文本：从 [start] 起 [length] 个 UTF-16 码元，对应 [actions]。 */
    data class Chunk(val start: Int, val length: Int, val actions: List<TextDiffPlanner.Action>)

    /** 一次发送的结局。 */
    sealed class Result {
        /** 草稿是空的：什么都没发，也没动草稿。 */
        object Empty : Result()

        data class Sent(val chars: Int) : Result()

        data class Failed(val sentChars: Int, val remainingChars: Int, val message: String) : Result()
    }

    /** 输入框里的整段文字（本地草稿）。 */
    var draft: String = ""
        private set

    /** 面板上要显示的一行状态（成功/失败），null 表示不显示。 */
    var notice: String? = null
        private set

    /** 上一条 [notice] 是不是失败：面板用它选颜色（危险色 vs 常态）。 */
    var failed: Boolean = false
        private set

    /** 用户改了一次输入框。**只改草稿**：这里没有网络回调，也就没有「边打字边发」。 */
    fun edit(next: String) {
        draft = next
    }

    /** 断开 / 收起面板时清空（不发包：草稿本来就没走到远端）。 */
    fun clear() {
        draft = ""
        notice = null
        failed = false
    }

    /**
     * 把草稿切成按序投递的块：全都能按键表达时一个字符一块（中途失败才知道停在哪），
     * 有一个表达不了就整段走文本通道。
     */
    fun chunks(lockedModifiers: Set<Int> = emptySet()): List<Chunk> {
        if (draft.isEmpty()) return emptyList()
        if (ScanCodes.planForText(draft) == null) {
            return listOf(Chunk(0, draft.length, TextDiffPlanner.emit(draft, lockedModifiers)))
        }
        return draft.indices.map { index ->
            Chunk(index, 1, TextDiffPlanner.emit(draft.substring(index, index + 1), lockedModifiers))
        }
    }

    /**
     * 发送草稿：逐块调用 [deliver]，全部成功才清空。
     *
     * [deliver] 抛异常即视为「从这一块起没发出去」，之后一块都不再投递（通道已不可信）。
     */
    fun send(lockedModifiers: Set<Int> = emptySet(), deliver: (Chunk) -> Unit): Result {
        val chunks = chunks(lockedModifiers)
        if (chunks.isEmpty()) {
            notice = "输入框是空的，没有可发送的内容"
            failed = false
            return Result.Empty
        }
        var sentChars = 0
        for (chunk in chunks) {
            // 投递方是任意实现（socket 写、假后端），它抛什么不重要，「这一块没发出去」才重要。
            // 用 runCatching 而不是 catch(Exception)：Error 要原样抛回（OOM/栈溢出不该被当成
            // 「发送失败」吞掉），下面这一行把 Error 重新扔出去。
            val failure = runCatching { deliver(chunk) }.exceptionOrNull()
            if (failure == null) {
                sentChars += chunk.length
                continue
            }
            if (failure is Error) throw failure
            val remaining = draft.substring(sentChars)
            draft = remaining
            failed = true
            val message = failure.message ?: "通道异常"
            notice = "发送失败：" + message +
                "（已发出 $sentChars 个字符，剩下 ${remaining.length} 个还在输入框，可重试）"
            return Result.Failed(sentChars, remaining.length, message)
        }
        draft = ""
        failed = false
        notice = "已发送 $sentChars 个字符"
        return Result.Sent(sentChars)
    }
}
