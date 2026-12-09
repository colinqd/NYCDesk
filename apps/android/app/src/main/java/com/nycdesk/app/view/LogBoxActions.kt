package com.nycdesk.app.view

/**
 * 日志盒标题行上的两个动作（NYCD-186），以及整页日志的出口（NYCD-196）。
 *
 * 用户原话：「主页面顶部的日志按钮跟被控端和主控端底部的日志重复。清除掉主页面顶部的日志按钮和功能。
 * 主控端和被控端底部的日志添加清除按钮，可以一键清除日志。」
 *
 * 所以整页日志的入口从顶栏挪到了这两个日志盒的标题行：入口只有一处，但它就在用户看日志的地方。
 * 文案与「清空之后落到什么状态」放在这里，是因为它们要能被 JVM 单测钉住 —— 按钮本身点不到，
 * 但「清完缓冲是空的、空态那句话是什么」可以。
 *
 * NYCD-196 之后这里多了**出口**这一半：入口搬进日志盒时只搬了入口，整页日志没有任何关闭控件，
 * 而唯一的程序出口（系统返回）硬编码回主页 —— 用户看到的就是「打开了关不掉」。现在页内关闭控件与
 * 系统返回共用 [backClosesLogPage] / [returnPageOnClose] 这一份判据，界面只执行结论。
 */
object LogBoxActions {

    const val CLEAR_TEXT = "清除"

    const val VIEW_ALL_TEXT = "查看全部"

    /** 整页日志页内的关闭控件：一个按钮说清「从哪来回哪去」，不靠用户猜到系统返回。 */
    const val CLOSE_TEXT = "‹ 返回"

    const val CLOSE_DESC = "返回上一页（关闭日志）"

    /**
     * 日志盒固定展示的行数（NYCD-196）。
     *
     * 日志盒回答的是「刚刚发生了什么」：最近两行就够，一行太少会丢配对失败那种两行才说完的原因，
     * 三行以上就要挤掉页面正文。详细内容一律走「查看全部」。
     */
    const val PREVIEW_LINES = 2

    /** 按钮旁必须写清的边界：清的只是界面缓冲。 */
    const val CLEAR_NOTE = "清除只清这份界面缓冲；连接日志不写磁盘文件，也不上传"

    /** 整页日志的唯一入口。 */
    const val PAGE_ENTRY = "页面底部日志盒的标题行"

    /**
     * 整页日志开着时，一次返回**只关这一层**。
     *
     * 判据必须排在 [BackPolicy] 前面：日志页开着时当前页可能仍是某一页（整页日志不参与导航），
     * 一旦让返回落到两级退出上，用户点开日志后返回会变成「弹退出确认」而不是关日志。
     */
    fun backClosesLogPage(pageOpen: Boolean): Boolean = pageOpen

    /**
     * 关掉整页日志之后落到哪一页：**打开它的那一页**。
     *
     * 以前硬编码回主页：从主控端点「查看全部」再返回，人被扔到主页、会话画面一起被盖掉 ——
     * 用户读成「日志关不掉」，因为页面上什么都没「关」，只是人换了地方。
     */
    fun returnPageOnClose(origin: AppShell.Page): AppShell.Page = origin

    /** 清空之后正文要落到的空态（与 [ConnectLog.EMPTY] 同一句，不另写一份）。 */
    val EMPTY_TEXT: String = ConnectLog.EMPTY

    /**
     * 一键清空：缓冲置空并返回空态正文。界面拿返回值直接落字，不需要再判断一次。
     */
    fun clear(log: ConnectLog): String {
        log.clear()
        return log.text()
    }
}
