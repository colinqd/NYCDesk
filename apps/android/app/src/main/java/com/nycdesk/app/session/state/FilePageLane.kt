package com.nycdesk.app.session.state

/**
 * 「文件」这一路的状态：文件管理页是否打开，以及被对端拒收的原因（NYCD-494）。
 *
 * 为什么单独成类：其余四条通道是开关（开/关），文件是一个**页面** —— 开与关由页面
 * 生命周期驱动（打开置真、关闭置假），不再拿 toggle 去猜：旧实现里页面被返回键或
 * 会话结束关掉后 `filesOpen` 还停在 true，下一次点「文件」先被当成「再点一次关闭」，
 * 页面却照常打开，状态与页面从此对不上。
 */
class FilePageLane {
    var open: Boolean = false
        private set

    var problem: String = ""
        private set

    /** 文件管理页已打开（界面事实）。 */
    fun onOpened() {
        open = true
    }

    /** 文件管理页已关闭（返回键 / 关闭按钮 / 会话结束）：状态跟着页面回到关。 */
    fun onClosed() {
        open = false
    }

    /** 对端拒收文件：这一路当场变灰，原因写清楚（重试无用，别让人反复点）。 */
    fun onRejected(reason: String) {
        problem = reason.ifEmpty { SessionControl.FILE_REJECTED_FALLBACK }
        open = false
    }

    /** 会话建立 / 结束：页面状态与被拒原因都不带进下一场。 */
    fun reset() {
        open = false
        problem = ""
    }

    /** 一条通道的按钮投影：被拒 = 灰 + 原因；页面开着 = 开；否则 = 关 + 点它去哪。 */
    fun view(lane: ControlLane): LaneView = when {
        problem.isNotEmpty() -> LaneView(lane, LanePhase.UNAVAILABLE, problem)
        open -> LaneView(lane, LanePhase.ON, "文件管理页已打开：发送文件 / 看传输与通道状态")
        else -> LaneView(lane, LanePhase.OFF, "点一下打开文件管理页（发送文件 / 看传输与通道状态）")
    }
}
