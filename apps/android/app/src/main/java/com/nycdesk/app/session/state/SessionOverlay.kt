package com.nycdesk.app.session.state

import com.nycdesk.app.view.SessionDock

/**
 * 会话里**哪一块面板开着**（同一时刻最多一块）。纯数据类，零 `android.*` 依赖。
 *
 * 为什么要有这一块：改前四块浮窗各自一个可见性（控制面板走 `PanelVisibility.input`、信息面板
 * 走自己的 `visibility`、文件面板又一个、输入区靠 `keyboardAnchor.collapsed`），于是
 * 「同时开着三块、互相压住」在结构上就是可能的 —— 用户抱怨「挡画面」的一半来源在这里。
 *
 * 现在的规矩：
 *   * **互斥**：打开一块自动关掉别的（[tap]）。抽屉叠抽屉是上一版最贵的一课；
 *   * **一次点击到位**：只看画面（全部关闭）时，点键盘就是「能打字」、点文件就是「面板开着」，
 *     中间没有「先展开容器再找按钮」那一步（[tapsToUsable] 钉住这条，单测覆盖）；
 *   * **再点一次关闭**：同一个槽位是开关，不是「只开不关」。
 *
 * 鼠标面板也在这套互斥里：它是浮动的（可以拖到拇指舒服的位置），但同一时刻只它一块可见。
 * 这样「屏幕上永远最多一块面板」是结构成立的，不靠摆放顺序去凑。
 */
data class SessionOverlay(
    val keyboard: Boolean = false,
    val file: Boolean = false,
    val detail: Boolean = false,
    val more: Boolean = false,
    val mouse: Boolean = false,
) {

    /** 当前开着的那一块（槽位 id）；全部关闭时 null = 「只看画面」。 */
    val openId: String?
        get() = when {
            keyboard -> SessionDock.KEYBOARD
            file -> SessionDock.FILE
            mouse -> SessionDock.MOUSE
            detail -> SessionDock.DETAIL
            more -> SessionDock.MORE
            else -> null
        }

    fun isOpen(id: String): Boolean = openId == id

    /** 全部关闭：回到「只看画面」。 */
    fun closed(): SessionOverlay = NONE

    /**
     * 点一枚底栏槽位。
     *
     * 点同一枚 = 关（[openId] 回到 null）；点别的 = 换成它。键盘 / 文件因此在**一次点击**内
     * 从「只看画面」到达可用态 —— 这一条是用户 2026-12-04 的硬要求，单测按点击次数断言。
     */
    fun tap(id: String): SessionOverlay {
        val target: SessionOverlay = when (id) {
            SessionDock.KEYBOARD -> copy(keyboard = true)
            SessionDock.FILE -> copy(file = true)
            SessionDock.MOUSE -> copy(mouse = true)
            SessionDock.DETAIL -> copy(detail = true)
            SessionDock.MORE -> copy(more = true)
            else -> return this
        }
        return if (openId == id) NONE else target.only(id)
    }

    /** 只留下 [id] 那一块：互斥的唯一实现点。 */
    private fun only(id: String): SessionOverlay = SessionOverlay(
        keyboard = id == SessionDock.KEYBOARD,
        file = id == SessionDock.FILE,
        mouse = id == SessionDock.MOUSE,
        detail = id == SessionDock.DETAIL,
        more = id == SessionDock.MORE,
    )

    companion object {
        val NONE = SessionOverlay()

        /**
         * 「只看画面」时**点一下**能否直接用上 [id]。
         *
         * 它证的就是那句用户要求：中间不许有「先展开某一个容器、再找那枚按钮」的一步 ——
         * 谁把 [tap] 改成两步（例如先开「更多」再进键盘），这里立刻变 false。
         */
        fun usableAfterOneTap(id: String): Boolean = NONE.tap(id).isOpen(id)
    }
}

/**
 * 「诊断读数」这个子开关（顶上的调试条 + 详情里的连接详情块）。
 *
 * 它**不是**面板可见性：详情抽屉开着的时候它可以关，关着的时候它的状态也照记。
 * 改前它与「窗口是否显示」共用一个 `PanelVisibility`，于是「想看图就得忍着信息条」——
 * 这次把它拆干净：面板归 [SessionOverlay]，读数归这里，`diag` 跨会话记住。
 */
data class DiagReadout(val on: Boolean = true) {
    fun toggled(): DiagReadout = DiagReadout(!on)
}
