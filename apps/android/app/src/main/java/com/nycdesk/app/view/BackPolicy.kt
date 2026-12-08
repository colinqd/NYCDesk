package com.nycdesk.app.view

/**
 * 返回手势的结论（NYCD-186，用户 2026-12-08）。
 *
 * 用户原话：「程序从边缘往中间滑动一次就直接退出程序回到桌面不方便，改为连续滑动两次弹出
 * 退出确认对话框，确认后退出程序。否则，只滑动一次的话回到上一页面。」
 *
 * 为什么单独成一份：Activity 里判不出来也就测不了。这里只有输入（当前是否在主页、距上次
 * 返回多少毫秒）和输出（三种动作），JVM 单测直接跑；[com.nycdesk.app.MainActivity] 只执行结论。
 *
 * 一条边界：**在主页第一次滑什么都不做**（[Action.Ignore]），不退出、也不弹框 —— 退出必须
 * 是「两下」这个刻意的动作，一下就走会重演用户报的那个「一不小心就没了」。
 */
object BackPolicy {

    /** 两次返回算「连续」的窗口。2 秒：够慢手连着滑完，又短到不会把无关的两次算成一次。 */
    const val DOUBLE_WINDOW_MS = 2_000L

    /** 退出确认框：标题 / 正文 / 两个按钮。正文必须写清后果（会话会断）。 */
    const val EXIT_TITLE = "退出 NYCDesk？"

    const val EXIT_MESSAGE = "退出后正在进行的会话会断开。"

    const val EXIT_CONFIRM = "退出"

    const val EXIT_CANCEL = "取消"

    enum class Action {
        /** 回上一页：不在主页时一律回主页（整页日志、设置、被控端页都算「上一页」）。 */
        NavigateBack,

        /** 在主页连着滑了两次：弹退出确认。 */
        ShowExitConfirm,

        /** 在主页第一次滑：不动，只记下时间等第二下。 */
        Ignore,
    }

    /**
     * [sinceLastBackMs] 是距上一次返回的毫秒数；第一次返回（还没记过）传 null。
     *
     * 负数（时钟被改过）按「不是连续两次」处理：宁可不弹框，也别让一次莫名其妙的回拨
     * 把用户直接推到退出确认上。
     */
    fun decide(onHome: Boolean, sinceLastBackMs: Long?): Action = when {
        !onHome -> Action.NavigateBack
        sinceLastBackMs == null -> Action.Ignore
        sinceLastBackMs in 0..DOUBLE_WINDOW_MS -> Action.ShowExitConfirm
        else -> Action.Ignore
    }
}
