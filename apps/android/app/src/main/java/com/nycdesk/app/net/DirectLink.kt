package com.nycdesk.app.net

import java.net.UnknownHostException

/**
 * 直连（**不经信令服务器**）的整条建链：核实被控端身份 → 首次确认 → 钉住身份建会话。
 *
 * 为什么要单独一个模块而不是在 Activity 里多一个 if：这条路径的核心承诺是
 * 「一个包都不发给信令服务器」。把信令客户端、TLS 探测、会话通道收进同一个
 * [ConnectionFactory] 之后，直连分支只拿到这个接口 —— 单测可以把它的 `signaling`
 * 换成一被调用就 fail 的桩，于是「有没有偷偷连信令」变成一条可断言的**结构**事实，
 * 而不是靠在日志里找不到某个地址来反推（NYCD-163 任务书第 1 条）。
 *
 * 顺序是安全语义，不是实现细节：
 *   1. 先做一次**只握手、不建会话**的 TLS 探测，拿到对端证书指纹 —— 这一步不发送配对码，
 *      也不发任何会话帧；
 *   2. 指纹与记录一致 → 直接建会话；第一次见 → 必须用户确认；变了 → 拒绝（没有「继续」）；
 *   3. 建会话时仍然**钉住这个指纹**（[SessionChannel.open] 的 `typedPin`）：探测与会话是两条
 *      TCP，中间被换掉的话第二段会以 `TLS_PIN_MISMATCH` 失败，而不是换一张证书继续聊。
 *
 * 纯 Kotlin：只依赖 [SessionChannel] / [DirectPinStore] / [DirectPin]，JVM 单测直接跑。
 */
object DirectLink {

    /** 失败发生在哪一步：探测（还没到会话）与会话（已在指纹之内）处置不同。 */
    enum class Stage(val label: String) {
        IDENTITY("核实被控端身份"),
        SESSION("建立会话通道"),
    }

    /** 每个阶段的自动重试次数上限（只对 [retriable] 认可的那几类失败生效）。 */
    private const val MAX_RETRIES = 1

    /** 一次尝试的结局：要么有值，要么带着异常 —— 两者不会同时有、也不会同时无。 */
    private class Attempt<T>(val value: T?, val error: Throwable?)

    private inline fun <T> once(block: () -> T): Attempt<T> =
        try {
            Attempt(block(), null)
        } catch (e: Exception) {
            Attempt(null, e)
        }

    /**
     * 能不能自动重试一次 —— **白名单**，只放「超时」与「连不上/不可达」两类。
     *
     * 为什么白名单而不是黑名单：黑名单会让以后新加的错误码自动变成"可重试"，而身份类错误
     * 一旦进了重试就会被洗成「连接超时」（NYCD-34 的现场：错 pin 的表现是 SRP_TIMEOUT）。
     * 所以身份/认证类的**否定**写在最前，之后只放行明确可重试的几个类型。
     *
     * 为什么允许重试：现场是「宿主刚重启，7812 已在 listen 但 accept 循环还没回来」——
     * 第一次连接撞在启动空白里，第二次连的时候那件事已经过去了（COL-264 追查，宿主自报
     * 首次等待 20.3 s、第二次每步 0.1~0.5 s）。重试的是"这次没轮到"，不是"身份有问题"。
     */
    internal fun Throwable.retriable(): Boolean {
        if (this.identityFailure()) return false
        return findCause<java.net.SocketTimeoutException>() != null ||
            findCause<java.net.ConnectException>() != null ||
            findCause<java.net.NoRouteToHostException>() != null
    }

    private fun Throwable.identityFailure(): Boolean {
        if (findCause<TlsIdentityChangedException>() != null) return true
        if (findCause<TlsPinMismatchException>() != null) return true
        // 任何证书类失败都不重试：未知的证书错误码（过期、链不完整、未来新加的）也必须走同一条否定，
        // 否则凭字符串认不出来就会被重试一次，再被后来那次超时洗成「连接超时」。
        if (findCause<java.security.cert.CertificateException>() != null) return true
        val text = describe(this).lowercase()
        return text.contains("srp") || text.contains("auth_failed") || text.contains("pair_code")
    }

    /** 重试要留一行：哪一步、第几次、为什么。否则现场只剩「第一次就失败」，看不出重试发生过。 */
    private fun logRetry(stage: Stage, attempt: Int, e: Throwable, target: DirectAddress.Target) {
        android.util.Log.w(
            "nycdesk",
            "direct_retry addr=${target.addr} stage=${stage.name} attempt=$attempt reason=${describe(e)}",
        )
    }

    /**
     * 直连这条路上会碰到的三种"外面的东西"。生产实现见 `MainActivity.connectFactory`。
     *
     * `signaling` 放在这里**只**为了证明直连没碰它：本文件从头到尾没有调用它，
     * 也不该有 —— 直连的定义就是"没有信令"。
     */
    interface ConnectionFactory {
        fun signaling(host: String, port: Int, trust: SignalingTrust): SignalingClient

        /** 对 `host:port` 做一次 TLS 握手，返回对端证书的身份 pin（64 位 hex）。 */
        fun presentedPin(target: DirectAddress.Target): String

        /** 用钉住的 pin 与配对码建会话（TLS + SRP 都在里面）。 */
        fun session(target: DirectAddress.Target, pinHex: String, pairingCode: String): SessionChannel.Opened
    }

    sealed class Outcome {
        /** 会话已经建好。[firstUse] = 这次是首次确认后新建的记录。 */
        class Connected(
            val opened: SessionChannel.Opened,
            val target: DirectAddress.Target,
            val pin: String,
            val firstUse: Boolean,
        ) : Outcome()

        /**
         * 没有会话。 [message] 是给用户的一句人话（主界面那行红字），
         * [detail] 是技术细节（进日志与「详情」，用户反馈时要念的那句）。
         *
         * [retriable] 只对瞬时网络失败（连接拒绝/超时/不可达）为真：自动重连撞上宿主重启的
         * 2 秒空白时要能继续烧退避预算；身份、pin、配对码类失败必须为假，不许被重试洗掉。
         */
        class Refused(
            val message: String,
            val detail: String,
            val retriable: Boolean = false,
        ) : Outcome()
    }

    /**
     * 走完直连连。
     *
     * 每一步失败后**最多再试一次**，而且只有 [retriable] 认可的超时/不可达才重试：
     * 身份变了、pin 不匹配、配对码错这些是确定的事实，重试只会把它们洗成「连接超时」。
     *
     * @param onStage 每换一步就叫一次：界面那行「正在…」据此推进（核实身份 → 建立会话通道）。
     *   不传的话界面只能停在第一步，直到失败才更新 —— 用户会以为它卡在核实身份。
     * @param confirm 首次连接的确认：返回 false = 用户拒绝（或界面已经不在）。
     *   在**调用线程**上同步调用，实现负责切到 UI 线程并等结果。
     */
    fun open(
        target: DirectAddress.Target,
        code: String,
        pins: DirectPinStore,
        factory: ConnectionFactory,
        onStage: (Stage) -> Unit = {},
        confirm: (DirectPin.Verdict.FirstUse, DirectAddress.Target) -> Boolean,
    ): Outcome {
        onStage(Stage.IDENTITY)
        var probe = once { factory.presentedPin(target) }
        var probeAttempt = 1
        while (probe.value == null && probeAttempt <= MAX_RETRIES && probe.error!!.retriable()) {
            logRetry(Stage.IDENTITY, probeAttempt, probe.error!!, target)
            probeAttempt++
            probe = once { factory.presentedPin(target) }
        }
        val presented = probe.value ?: return refuse(Stage.IDENTITY, probe.error!!, target)
        val firstUse: Boolean
        when (val verdict = DirectPin.decide(pins.pinFor(target.key), presented)) {
            is DirectPin.Verdict.Changed ->
                return Outcome.Refused(
                    DirectPin.changedMessage(target.addr, verdict),
                    "identity changed addr=${target.addr}",
                )
            is DirectPin.Verdict.Match -> firstUse = false
            is DirectPin.Verdict.FirstUse -> {
                // 用户没确认就不落盘：这一刻还没有人对"这就是那台机器"表过态。
                if (!confirm(verdict, target)) {
                    return Outcome.Refused(DirectPin.cancelledMessage(target.addr), "identity not confirmed")
                }
                pins.remember(target.key, presented)
                firstUse = true
            }
        }
        onStage(Stage.SESSION)
        var session = once { factory.session(target, presented, code) }
        var sessionAttempt = 1
        while (session.value == null && sessionAttempt <= MAX_RETRIES && session.error!!.retriable()) {
            logRetry(Stage.SESSION, sessionAttempt, session.error!!, target)
            sessionAttempt++
            session = once { factory.session(target, presented, code) }
        }
        val opened = session.value ?: return refuse(Stage.SESSION, session.error!!, target)
        // 日志只说"这次用了哪条身份来源"，不写指纹（`secret` 门禁对 pin 进日志零容忍）。
        android.util.Log.i(
            "nycdesk",
            "direct_connected addr=${target.addr} first_use=$firstUse identity=tofu",
        )
        return Outcome.Connected(opened, target, presented, firstUse)
    }

    /**
     * 失败 → （给用户的一句，给详情的一句）。
     *
     * 五类失败各有各的下一步（地址不可达 / 端口拒连 / 证书不符 / 配对码错 / 超时），
     * 所以不能统一成「连接失败：<异常原文>」。能复用 [ConnectProgress.failureHint] 的走它
     * （文案只有一份），这里只补它认不出来的三种：身份变了、配对码错、主机名解析不了。
     */
    fun refuse(stage: Stage, e: Throwable, target: DirectAddress.Target): Outcome.Refused {
        val detail = describe(e)
        val text = detail.lowercase()
        // 身份类失败要把**新旧两个指纹**摆出来：只说「证书不对」时，用户分不清是自己重装过
        // 还是有人在中间。包在 SSLHandshakeException 里也要取到（JSSE 会把 cause 藏一层）。
        val changed = e.findCause<TlsIdentityChangedException>()
        val mismatch = e.findCause<TlsPinMismatchException>()
        val message = when {
            changed != null ->
                "被控端 ${target.addr} 的身份变了：上次 ${TofuStore.prefix(changed.knownPin)}，" +
                    "这次 ${TofuStore.prefix(changed.presentedPin)}。已拒绝连接 —— 可能是被控端" +
                    "重装了或换了证书；确认是它本人之后，在「${DirectPinStore.CLEAR_ENTRY}」里清掉它再重连" +
                    "（会清掉全部直连身份）。"
            mismatch != null ->
                "被控端 ${target.addr} 出示的证书与记录的不是同一张：" +
                    "记录 ${mismatch.expected.joinToString("、") { TofuStore.prefix(it) }}，" +
                    "这次 ${TofuStore.prefix(mismatch.actual)}。已拒绝连接；如果你确实换过证书，" +
                    "在「${DirectPinStore.CLEAR_ENTRY}」里清掉它再重连（会清掉全部直连身份）。"
            // 关链不是认证失败：以前这句被归进「TLS 没握上手 → 对端可能不是被控端」，
            // 用户照着那句去改端口，而真实原因是上一场会话刚收尾（NYCD-202）。
            stage == Stage.SESSION && linkClosedByPeer(detail) ->
                "被控端 ${target.addr} 在建立会话通道时关闭了连接（不是配对码错，也不是超时）。" +
                    "通常是它刚结束上一条会话、还没回到等待状态：等一两秒再试；" +
                    "连续出现请查看被控端日志里的 session.done / serve_session_end。"
            stage == Stage.SESSION && detail.contains("TLS_PIN_MISMATCH") ->
                "被控端 ${target.addr} 出示的证书与刚刚确认的不是同一张，已拒绝连接。" +
                    "中间可能有人换掉了它 —— 先查清网络，再重连。"
            detail.contains("TLS_CHAIN_INCOMPLETE") ||
                detail.contains("TLS_CERT_") ->
                "被控端 ${target.addr} 的证书不可用（${e.javaClass.simpleName}），已拒绝连接。" +
                    "如果确实是你换了证书，请在「${DirectPinStore.CLEAR_ENTRY}」里清掉它再重连" +
                    "（会清掉全部直连身份）。"
            detail.contains(SessionClient.SRP_DOWNGRADE) ->
                "被控端 ${target.addr} 在配对码握手之前先发了画面/统计数据：本次连接无法确认它不是" +
                    "冒充的，已断开。确认它就是自己的机器；如果一直这样，把被控端升级到当前版本再连。"
            detail.contains("AUTH_FAILED") || detail.contains("PAIR_CODE") ->
                "配对码不对：被控端 ${target.addr} 拒绝了这个码。确认手机上的码与被控端显示的一致" +
                    "（旧的 6 位数字码仍然可用）。"
            // SRP 还没谈完通道就没了：那不是"码错"，而是对面根本不是被控端（端口填成别的服务）。
            detail.contains("SRP") && (detail.contains("关闭") || detail.contains("closed") ||
                detail.contains("timed out") || detail.contains("超时")) ->
                "被控端 ${target.addr} 在配对码握手时断开了连接：确认这个端口是被控端的会话端口" +
                    "（它可能是个别的服务）。"
            detail.contains("SRP") ->
                "配对码握手没通过（${target.addr}）：确认码没抄错；仍然是这个提示的话，" +
                    "请看「连接日志」里的技术原文。"
            e.findCause<UnknownHostException>() != null ->
                "找不到 ${target.addr}：域名解析不出来。确认地址没写错，或改用它的 IP 地址。"
            text.contains("unreachable") || text.contains("no route") ->
                "到 ${target.addr} 的地址不可达：确认手机与它在同一个网络（同一 WiFi 或已做端口映射）。"
            else -> ConnectProgress.failureHint(ConnectStage.CHANNEL, detail, target.addr, direct = true)
                ?: "连不上 ${target.addr}：$detail"
        }
        return Outcome.Refused(message, "${stage.label}：$detail", retriable = e.retriable())
    }

    /** 对端在 TLS 握手期关掉连接（RST/EOF）：说"关链"，不许说成认证失败或超时。 */
    private fun linkClosedByPeer(detail: String): Boolean {
        val lower = detail.lowercase()
        return lower.contains("connection closed") || lower.contains("connection reset") ||
            lower.contains("econnreset") || lower.contains("broken pipe") ||
            lower.contains("eofexception")
    }

    /** 异常链的简短描述（类名 + 消息）；`详情` 与日志共用一份。 */
    fun describe(e: Throwable): String = buildString {
        var current: Throwable? = e
        var depth = 0
        while (current != null && depth < 3) {
            if (depth > 0) append(" ← ")
            append(current.javaClass.simpleName)
            current.message?.trim()?.takeIf { it.isNotEmpty() }?.let { append(": ").append(it) }
            current = current.cause
            depth++
        }
    }
}

/** 在异常链里找某个类型（JSSE 会把 SSLHandshakeException 包在 IOException 外面）。 */
internal inline fun <reified T : Throwable> Throwable.findCause(): T? {
    var current: Throwable? = this
    while (current != null) {
        if (current is T) return current
        val next = current.cause
        if (next === current) return null
        current = next
    }
    return null
}
