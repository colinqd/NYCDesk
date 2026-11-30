package com.nycdesk.app.session

/**
 * 断线/配对失败时给用户看的话：**按原因分开写**，不再一条通稿。
 *
 * 为什么要有这个类：原来那句通稿写着「配对码也只能用一次：断开之后需要在宿主端重新发起配对，
 * 拿到新的配对码再回来连接」——自从被控端自设配对码（`--pair-code`，长期有效、不被 lookup
 * 消费）上线之后，这句话对绝大多数用户就是错的：断开重连**不需要换码**。误导的处置建议比
 * 没有建议更贵：用户会跑去被控端重新取码，而真正的问题（宿主进程没了）原地不动。
 *
 * 判定口径：只看我们**确实拿得到**的证据（异常类型与消息文本）。拿不到证据就不猜处置，
 * 只陈述发生了什么——猜错的处置建议会把用户引到错的方向。
 */
enum class SessionDropKind {
    /** 对端关闭了连接（宿主退出、被停止，或被别的会话顶掉后断开）。 */
    PEER_CLOSED,

    /** 网络层断了（超时、切网、信号掉了）。 */
    NETWORK,

    /** 码根本查不到：随机码用过/过期，或自设码在当前宿主上不存在。 */
    CODE_INVALID,

    /** 码过期（随机码默认 10 分钟 TTL）。 */
    CODE_EXPIRED,

    /** 认不出来的原因。 */
    UNKNOWN,
}

/** 一段可以直接摆到界面上的说明：标题 + 一句「所以现在该做什么」。 */
data class SessionDropNotice(val kind: SessionDropKind, val title: String, val guidance: String) {
    companion object {
        /** 会话建立后断线：证据只有读循环抛出来的异常。 */
        fun forSessionDrop(detail: String?): SessionDropNotice {
            val kind = classify(detail)
            return when (kind) {
                SessionDropKind.NETWORK -> SessionDropNotice(
                    kind,
                    "连接中断",
                    "与服务器的连接断开了（网络切换、信号掉了或超时）。确认网络恢复后重连即可，" +
                        "同一台被控端用原来的配对码——自设码不会因为连接过一次而失效。",
                )

                SessionDropKind.PEER_CLOSED, SessionDropKind.UNKNOWN -> SessionDropNotice(
                    SessionDropKind.PEER_CLOSED,
                    "会话已断开",
                    "被控端断开了这条会话：宿主进程退出、被停止，或网络在中间被掐断。" +
                        "如果它还在运行，用**原来的配对码**直接重连即可——自设配对码不会因为连接过一次而失效，" +
                        "只有服务器随机生成的码才是用一次就作废。" +
                        "被控端一次只服务一条会话：如果另一台主控端正连着它，等对方断开后再连。",
                )

                // 会话已经建立，码在这个阶段不可能"无效"：落到这里说明分类器看到了
                // 码相关字样，但语义上仍是断线，按最保守的口径陈述。
                SessionDropKind.CODE_INVALID, SessionDropKind.CODE_EXPIRED -> SessionDropNotice(
                    SessionDropKind.PEER_CLOSED,
                    "会话已断开",
                    "被控端断开了这条会话。如果它还在运行，用原来的配对码重连即可。",
                )
            }
        }

        /** 连接阶段失败：证据是信令/会话通道抛出来的消息（含 error code）。 */
        fun forConnectFailure(detail: String?): SessionDropNotice {
            val kind = classify(detail)
            return when (kind) {
                SessionDropKind.CODE_EXPIRED -> SessionDropNotice(
                    kind,
                    "配对码已过期",
                    "随机生成的一次性码默认只有 10 分钟有效，请让被控端重新生成一个。" +
                        "如果被控端用的是自设配对码（--pair-code），它不会过期，请确认输入的是同一个码。",
                )

                SessionDropKind.CODE_INVALID -> SessionDropNotice(
                    kind,
                    "配对码无效",
                    "没有设备认领这个码：随机码要么已经被用过、要么已经过期；自设码则说明当前宿主没有用这个码。" +
                        "自设配对码是长期有效的，可以重复使用，断开后重连不用换码。",
                )

                SessionDropKind.NETWORK -> SessionDropNotice(
                    kind,
                    "连接中断",
                    "与信令服务器的连接断了（网络切换、信号掉了或超时）。确认网络恢复后重试即可。",
                )

                SessionDropKind.PEER_CLOSED, SessionDropKind.UNKNOWN -> SessionDropNotice(
                    SessionDropKind.UNKNOWN,
                    "连接失败",
                    "没能建立会话。如果被控端刚重启，等它重新注册后再试；配对码输入错误会显示成上一条。",
                )
            }
        }

        /**
         * 只看证据分类。
         *
         * 顺序有意义：码相关的判定排在最前——`PAIR_CODE_INVALID` 这类消息里也可能带
         * "closed" 之类的词，先按码判才不会把「码不对」说成「对端断开」。
         */
        internal fun classify(detail: String?): SessionDropKind {
            if (detail.isNullOrBlank()) {
                return SessionDropKind.UNKNOWN
            }
            val text = detail.lowercase()
            if (text.contains("pair_code_expired") || text.contains("配对码已过期")) {
                return SessionDropKind.CODE_EXPIRED
            }
            if (text.contains("pair_code_invalid") || text.contains("pair_code_taken") ||
                text.contains("配对失败") || text.contains("配对码")
            ) {
                return SessionDropKind.CODE_INVALID
            }
            if (text.contains("timeout") || text.contains("timed out") || text.contains("超时") ||
                text.contains("unreachable") || text.contains("no route") ||
                text.contains("network is unreachable") || text.contains("enetunreach")
            ) {
                return SessionDropKind.NETWORK
            }
            if (text.contains("对端关闭") || text.contains("eof") ||
                text.contains("reset") || text.contains("broken pipe") ||
                text.contains("closed") || text.contains("关闭")
            ) {
                return SessionDropKind.PEER_CLOSED
            }
            return SessionDropKind.UNKNOWN
        }
    }
}
