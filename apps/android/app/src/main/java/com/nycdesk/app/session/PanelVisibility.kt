package com.nycdesk.app.session

/**
 * 会话里两块面板的可见性（COL-80）：**各自独立、互不连动、状态记住**。
 *
 * 两块面板说的是两件事：
 *   * [diag]  —— 顶部那条诊断信息（信令 / IP / 坐标 / 回包），排查时看，平时嫌它挡画面；
 *   * [input] —— 点「面板」展开的输入面板（目标屏 / 软键盘 / 鼠标锁存），要输入时才要它。
 *
 * 合成一个开关是上一版的做法，代价是「想看图就得忍着信息条」或者反过来 —— 用户报的正是这个。
 *
 * 为什么把这条规则抽成纯数据类：连动的错法（改一个顺手把另一个也改了）在 UI 回调里看不出来，
 * 只有「两个开关各点几次、盯另一个纹丝不动」才能钉住，而那是 JVM 单测的活。
 * 错误提示（连接失败 / 锁屏 / 明文降级）**不在这两个开关的管理范围内**：它们有自己的常驻
 * 视图，两块面板都收起时也必须可见（用户定过的硬规则）。
 */
data class PanelVisibility(val diag: Boolean, val input: Boolean) {
    /** 任何一个要显示，承载它们的容器就得显示。 */
    val anyVisible: Boolean get() = diag || input

    fun toggledDiag(): PanelVisibility = copy(diag = !diag)

    fun toggledInput(): PanelVisibility = copy(input = !input)

    companion object {
        // 默认都开：与上一版「面板一打开就全都在」一致，不给老用户制造「东西不见了」的错觉。
        val DEFAULT: PanelVisibility = PanelVisibility(diag = true, input = true)
    }
}
