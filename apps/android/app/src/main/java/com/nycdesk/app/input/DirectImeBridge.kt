package com.nycdesk.app.input

/**
 * 直连文本输入的差分（纯逻辑，零 `android.*` 依赖）：把系统 IME 在隐形输入框里的
 * 变化换算成「该发给被控端的动作」。
 *
 * # 与缓冲模式（[KeyboardComposer]）的分工
 *
 * 缓冲模式有发送按钮，基准是「本地草稿」；直连没有按钮 —— IME 每把「已上屏文本」推进
 * 一步，被控端就要跟上一步。所以这里的基准是 [sent]「远端已确认收到的文本」，而不是
 * 输入框全文：组词区间（IME 还在编辑的拼音串）不算正文。
 *
 * 与桌面端 `ImeTextForwarder` 同一套口径（NYCD-437 的教训也一起带过来）：committed =
 * 全文去掉组词区间；committed 相对 [sent] 的差分交给 [TextDiffPlanner.plan] —— 纯追加
 * 按序发出、纯删除镜像成退格键、回改先退格再补发。两种输入法（GBoard / 搜狗）的差别
 * 只体现为组词区间的节奏（逐拍增长 / 某些路径不设区间直接 commit），处理路径相同：
 * 有区间就不发区间里的字，区间收起才发。
 *
 * # 投递与基准
 *
 * [plan] 只算不发；调用方（直连的投递层）把动作全部发成功之后才 [ack]，失败时基准
 * 不动 —— 下一条输入会从「远端真实已有」重新差分。[reset] 在会话结束 / 退出直连时清零。
 */
class DirectImeBridge {

    /** 一次差分的结果：[actions] 按序投递；[committed] 全部成功后作为新基准 [ack]。 */
    data class Plan(val actions: List<TextDiffPlanner.Action>, val committed: String)

    /** 远端已确认收到的文本（差分基准）。 */
    var sent: String = ""
        private set

    /**
     * 吃一次输入框变化（全文 + 组词区间，无区间传 -1, -1），返回要发给远端的动作。
     *
     * 组词区间非法（越界 / 起点不在文内）时当作没有组词：某些 IME 会留下脏区间，
     * 静默吞掉它等于丢字。区间里的字不发 —— committed 里根本没有它。
     *
     * [lockedModifiers] 是调用方在 UI 线程取的粘滞修饰键扫描码快照（[ModifierState] 只在
     * UI 线程改）：ASCII 击键按它展开成组合键，文本通道带不了修饰键保持现状。
     *
     * 文本动作在返回前按宿主单帧上限分块（[TextDiffPlanner.textActions]）：长中文粘贴不再
     * 整段丢在宿主 4096 码元的 `kMaxCodeUnits` 上。
     */
    fun plan(
        text: String,
        composingStart: Int,
        composingEnd: Int,
        lockedModifiers: Set<Int> = emptySet(),
    ): Plan {
        val valid = composingStart >= 0 && composingEnd <= text.length && composingStart < composingEnd
        val committed = if (valid) text.removeRange(composingStart, composingEnd) else text
        val actions = TextDiffPlanner.plan(sent, committed, lockedModifiers).flatMap { action ->
            when (action) {
                is TextDiffPlanner.Action.Key -> listOf(action)
                is TextDiffPlanner.Action.Text -> TextDiffPlanner.textActions(action.text, action.replaceLen)
            }
        }
        return Plan(actions, committed)
    }

    /** 差分里的动作全部发成功：基准推进到 [committed]。 */
    fun ack(committed: String) {
        sent = committed
    }

    /** 会话结束 / 退出直连：基准清零，输入框内容由投递层一并清（静音）。 */
    fun reset() {
        sent = ""
    }
}
