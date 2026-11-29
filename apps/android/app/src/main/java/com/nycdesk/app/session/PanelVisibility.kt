package com.nycdesk.app.session

/**
 * 会话里两块内容的可见性（COL-80 立的规矩，COL-81 之后容器变了、规矩没变）：
 * **各自独立、互不连动、状态记住**。
 *
 * 两块说的是两件事：
 *   * [diag]  —— 连接详情那一段（信令 / IP / 坐标 / 回包），排查时看，平时嫌它挡画面；
 *   * [input] —— 点「面板」展开的那块浮动窗口本身（目标屏 / 软键盘），要输入时才要它。
 *
 * 合成一个开关是 COL-79 之前的做法，代价是「想看图就得忍着信息条」或者反过来 —— 用户报的正是这个。
 *
 * 为什么把这条规则抽成纯数据类：连动的错法（改一个顺手把另一个也改了）在 UI 回调里看不出来，
 * 只有「两个开关各点几次、盯另一个纹丝不动」才能钉住，而那是 JVM 单测的活。
 * 错误提示（连接失败 / 锁屏 / 明文降级）**不在这两个开关的管理范围内**：它们有自己的常驻
 * 视图，面板收起时也必须可见（用户定过的硬规则）。
 */
data class PanelVisibility(val diag: Boolean, val input: Boolean) {
    fun toggledDiag(): PanelVisibility = copy(diag = !diag)

    companion object {
        // 默认都开：与上一版「面板一打开就全都在」一致，不给老用户制造「东西不见了」的错觉。
        val DEFAULT: PanelVisibility = PanelVisibility(diag = true, input = true)
    }
}
