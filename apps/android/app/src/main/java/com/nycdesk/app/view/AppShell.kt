package com.nycdesk.app.view

/**
 * Android 端的页面骨架：顶栏 → 页面 → 底部导航 → 状态条（规格 §2 的 Material 等价物）。
 *
 * Android 没有「窗口」，ycdesk 的三栏布局在这里落成三件固定件：
 * 顶栏 = TopAppBar（品牌 + 当前页标题 + 状态徽标），侧栏 = 底部导航（四项），状态栏 = 底部状态条。
 * 页面本身是可纵向滚动的卡片流。
 *
 * 为什么是纯 Kotlin：导航项的顺序、状态条那一行的拼法、徽标的语气都是**三端共用的口径**
 * （`docs/ui-ia.md`），抽出来才能在 JVM 上钉住。见 [AppShellTest]。
 */
object AppShell {

    const val BRAND = "NYCDesk"

    /** 主页的副标题：一句话说清这个 App 的两个角色是什么关系。 */
    const val HERO_SUBTITLE = "在一台设备上控制另一台：主控端发起连接，被控端接受控制。"

    /**
     * 整页日志的标题。
     *
     * NYCD-186 起**顶栏没有日志入口了**（它与两个页面底部的日志盒重复）：入口只有一处，
     * 就是这两个日志盒标题行的「查看全部」（见 [LogBoxActions.VIEW_ALL_TEXT]）。
     */
    const val LOG_TITLE = "日志"

    /**
     * 四个页面，顺序就是底部导航的顺序。
     *
     * 主页排第一是这次改版的要点：改前首页直接是连接表单，用户先看到一排输入框，
     * 才在卡片上读到自己其实是「主控端」。先选角色，再谈怎么连。
     *
     * 这一页的名字用「主页」（NYCD-186，用户 2026-12-08）：它是这个 App 的首页，
     * 旧名字描述的是页面的作用，不是用户要找的地方。
     */
    enum class Page(val title: String, val navLabel: String) {
        ROLE("主页", "主页"),
        CONTROLLED("被控端", "被控端"),
        CONTROLLER("主控端", "主控端"),
        SETTINGS("设置", "设置"),
    }

    val NAV: List<Page> = listOf(Page.ROLE, Page.CONTROLLED, Page.CONTROLLER, Page.SETTINGS)

    /** 徽标 / 状态条的语气。颜色映射在界面层（这是纯 Kotlin，不碰资源）。 */
    enum class Tone { NEUTRAL, PRIMARY, SUCCESS, DANGER }

    fun toneFor(phase: ConnectScreen.Phase): Tone = when (phase) {
        ConnectScreen.Phase.IDLE -> Tone.NEUTRAL
        ConnectScreen.Phase.CONNECTING -> Tone.PRIMARY
        ConnectScreen.Phase.CONNECTED -> Tone.SUCCESS
        ConnectScreen.Phase.FAILED -> Tone.DANGER
    }

    /**
     * 底部状态条那一行：连接状态 · 被控状态 · 版本。
     *
     * [controlled] 传的是一句完整的话（例如「被控端未实现」），不是四个状态词：
     * 被控端在本端**整端没有实现**，说成「未连接」会让人以为连一下就能好。
     */
    fun statusLine(connect: ConnectScreen.Phase, controlled: String, version: String): String =
        connect.label + " · " + controlled + " · " + version

    /** 顶栏徽标上的字：与状态条同一份口径，不另写一套。 */
    fun badgeLabel(phase: ConnectScreen.Phase): String = phase.label

    /** 导航项的 contentDescription：底部只有一两个词，读屏要读出完整的一句。 */
    fun navDescription(page: Page): String = when (page) {
        Page.ROLE -> "主页：选择主控端还是被控端"
        Page.CONTROLLED -> "被控端：允许别人控制这台设备"
        Page.CONTROLLER -> "主控端：控制另一台设备"
        Page.SETTINGS -> "设置：设备、安全、外观与关于"
    }

    /** 进入会话时顶栏、底部导航、状态条全部让位给画面（与改前隐藏页签同一条理由）。 */
    fun shellVisibleInSession(): Boolean = false
}
