package com.nycdesk.app.view

/**
 * 日志盒标题行上的两个动作（NYCD-186）。
 *
 * 用户原话：「主页面顶部的日志按钮跟被控端和主控端底部的日志重复。清除掉主页面顶部的日志按钮和功能。
 * 主控端和被控端底部的日志添加清除按钮，可以一键清除日志。」
 *
 * 所以整页日志的入口从顶栏挪到了这两个日志盒的标题行：入口只有一处，但它就在用户看日志的地方。
 * 文案与「清空之后落到什么状态」放在这里，是因为它们要能被 JVM 单测钉住 —— 按钮本身点不到，
 * 但「清完缓冲是空的、空态那句话是什么」可以。
 */
object LogBoxActions {

    const val CLEAR_TEXT = "清除"

    const val VIEW_ALL_TEXT = "查看全部"

    /**
     * 就地展开/收起的两个文字（标题行最右那个按钮）。
     *
     * 用文字而不是尖角字形：日志盒右侧已经有「查看全部」「清除」，一枚三角会被读成第三个
     * 「去别处看」的按钮；而「有展开没有收起」正是用户报的那条（NYCD-186 现场）。
     */
    const val EXPAND_TEXT = "展开"

    const val COLLAPSE_TEXT = "收起"

    /** 收起时按钮写「展开」，展开时写「收起」——按钮上永远是**下一步能做的事**。 */
    fun toggleLabel(open: Boolean): String = if (open) COLLAPSE_TEXT else EXPAND_TEXT

    /** 按钮旁必须写清的边界：清的只是界面缓冲。 */
    const val CLEAR_NOTE = "清除只清这份界面缓冲；连接日志不写磁盘文件，也不上传"

    /** 整页日志的唯一入口。 */
    const val PAGE_ENTRY = "页面底部日志盒的标题行"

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
