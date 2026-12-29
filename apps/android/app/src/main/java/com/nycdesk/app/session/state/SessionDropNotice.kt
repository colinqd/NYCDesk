package com.nycdesk.app.session.state

/**
 * 断线/配对失败时给用户看的话：**按原因分开写**，不再一条通稿。
 *
 * 为什么要有这个类：原来那句通稿写着「配对码也只能用一次：断开之后需要在宿主端重新发起配对，
 * 拿到新的配对码再回来连接」——自从被控端自设配对码（`--pair-code`，长期有效、不被 lookup
 * 消费）上线之后，这句话对绝大多数用户就是错的：断开重连**不需要换码**。误导的处置建议比
 * 没有建议更贵：用户会跑去被控端重新取码，而真正的问题（宿主进程没了）原地不动。
 *
 * 判定口径：只看我们**确实拿得到**的证据（异常类型与消息文本里的错误码）。拿不到证据就不猜
 * 处置，只陈述发生了什么——猜错的处置建议会把用户引到错的方向。
 */
enum class SessionDropKind {
    /** 对端关闭了连接（宿主退出、被停止，或被别的会话顶掉后断开）。 */
    PEER_CLOSED,
    /** 网络层断了（超时、切网、信号掉了）。 */
    NETWORK,
    /** 码根本没对上：输错了，或被控端此刻不在服务器上（掉线/刚重启/旧会话还没收尾）。 */
    CODE_INVALID,
    /** 码过期（随机码默认 10 分钟 TTL）。 */
    CODE_EXPIRED,
    /** 码被另一台**在线**被控端占着（PAIR_CODE_TAKEN）。 */
    CODE_TAKEN,
    /** 服务器按「同一张码失败太多次」暂时限流（RATE_LIMITED）：码没改，只是现在不让查。 */
    RATE_LIMITED,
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
                    kind, "连接中断",
                    "与服务器的连接断开了（网络切换、信号掉了或超时）。确认网络恢复后重连即可，" +
                        "同一台被控端用原来的配对码——自设码不会因为连接过一次而失效。",
                )

                // 会话已经建立，码在这个阶段不可能"无效"：落到这里说明分类器看到了码相关的
                // 错误码，但语义上仍是断线，按最保守的口径陈述。
                SessionDropKind.CODE_INVALID, SessionDropKind.CODE_EXPIRED,
                SessionDropKind.CODE_TAKEN, SessionDropKind.RATE_LIMITED -> SessionDropNotice(
                    SessionDropKind.PEER_CLOSED, "会话已断开",
                    "被控端断开了这条会话。如果它还在运行，用原来的配对码重连即可。",
                )

                SessionDropKind.PEER_CLOSED, SessionDropKind.UNKNOWN -> SessionDropNotice(
                    SessionDropKind.PEER_CLOSED, "会话已断开",
                    "被控端断开了这条会话：宿主进程退出、被停止，或网络在中间被掐断。" +
                        "如果它还在运行，用**原来的配对码**直接重连即可——自设配对码不会因为连接过一次而失效，" +
                        "只有服务器随机生成的码才是用一次就作废。" +
                        "被控端一次只服务一条会话：如果另一台主控端正连着它，等对方断开后再连。",
                )
            }
        }

        /** 连接阶段失败：证据是信令/会话通道抛出来的消息（含 error code）。 */
        fun forConnectFailure(detail: String?): SessionDropNotice {
            val kind = classify(detail)
            return when (kind) {
                SessionDropKind.CODE_EXPIRED -> SessionDropNotice(
                    kind, "配对码已过期",
                    "随机生成的一次性码默认只有 10 分钟有效，请让被控端重新生成一个。" +
                        "如果被控端用的是自设配对码（--pair-code），它不会过期，请确认输入的是同一个码。",
                )

                // 服务端**故意**不区分「码输错了」与「码对应的设备不在线」（registry.go 的
                // invalidPairCodeMessage：两种都回同一个码、同一段文案，否则等于告诉攻击者
                // "这个码存在过"）。所以这里也不能替用户断言"你打错了"。
                SessionDropKind.CODE_INVALID -> SessionDropNotice(
                    kind, "配对码没对上",
                    "服务器没有把这张码对到任何被控端：输错了，或者被控端此刻不在服务器上（刚断线、刚重启，" +
                        "或者它还在收尾上一条会话——被控端一次只服务一条）。先按原码重试一两次；" +
                        "自设配对码长期有效，不用重新取码。",
                )

                SessionDropKind.CODE_TAKEN -> SessionDropNotice(
                    kind, "配对码被占着",
                    "这张自设码正被**另一台在线**被控端用着：停掉那一台，或在当前被控端换一个码。",
                )

                SessionDropKind.RATE_LIMITED -> SessionDropNotice(
                    kind, "暂时被限流",
                    "服务器按「同一张码失败太多次」暂时拒绝了查询——被控端刚断线、主控端连续重试时最容易撞上。" +
                        "码不用改，也不用重新取码；等十几秒再点一次，别连着点。",
                )

                SessionDropKind.NETWORK -> SessionDropNotice(
                    kind, "连接中断",
                    "与信令服务器的连接断了（网络切换、信号掉了或超时）。确认网络恢复后重试即可。",
                )

                SessionDropKind.PEER_CLOSED, SessionDropKind.UNKNOWN -> SessionDropNotice(
                    SessionDropKind.UNKNOWN, "连接失败",
                    "没能建立会话。如果被控端刚重启，等它重新注册后再试；配对码输入错误会显示成上一条。",
                )
            }
        }

        /**
         * 只看证据分类。
         *
         * 顺序有意义：码相关的判定排在最前——`PAIR_CODE_INVALID` 这类消息里也可能带
         * "closed" 之类的词，先按码判才不会把「码不对」说成「对端断开」。
         *
         * 只认**错误码**，不认中文措辞（2026-12-10，COL-242）：以前这里还匹配"配对码"三个字，
         * 于是限流文案「该配对码尝试次数过多」也被翻成「配对码无效」——用户看到一张没改过的码
         * 被判无效，而真正要做的是等十几秒再试。
         */
        internal fun classify(detail: String?): SessionDropKind {
            if (detail.isNullOrBlank()) {
                return SessionDropKind.UNKNOWN
            }
            val text = detail.lowercase()
            if (text.contains("pair_code_expired") || text.contains("配对码已过期")) {
                return SessionDropKind.CODE_EXPIRED
            }
            if (text.contains("pair_code_taken")) return SessionDropKind.CODE_TAKEN
            if (text.contains("rate_limited") || text.contains("尝试次数过多")) {
                return SessionDropKind.RATE_LIMITED
            }
            if (text.contains("pair_code_invalid") || text.contains("pair_code_required")) {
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
