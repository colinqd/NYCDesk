package com.nycdesk.app.net

/**
 * 连接过程的阶段：出问题时用户要能回答「卡在哪一级」。
 *
 * 为什么需要（2026-12-07，NYCD-160）：连接页按下「连接」之后到画面出来，界面一个字都不变；
 * 失败时抛出来的是 `failed to connect to /192.168.110.228 (port 7812) after 2000ms`
 * 或 `Read timed out`。那句话既没说卡在探测、拨号、TLS、pin、SRP 还是首帧，也没给出下一步
 * ——而「直连不通」与「被控端正服务着另一条会话」需要完全不同的处置。
 *
 * 阶段名与 [ConnectProgress.failureHint] 都放在纯 Kotlin 里：Activity 之外能单测，
 * 文案改错时测试先红，而不是等真机再发现。
 */
enum class ConnectStage(val label: String) {
    PREPARE("检查地址与配对码"),
    /**
     * 直连专有：先握手看清对端证书，再由用户确认/比对记录（NYCD-163）。
     * 信令那条路没有这一级 —— 它没有「一个用户填的地址」需要先验身份。
     */
    IDENTITY("核实被控端身份"),
    SIGNALING("连接信令服务器"),
    LOOKUP("核实配对码"),
    ROUTE("判定直连是否可达"),
    CHANNEL("建立会话通道"),
    FIRST_FRAME("等待首帧"),
}

object ConnectProgress {

    /**
     * 计划层给出的"这次连什么"那行字（连接页状态条的初值）。
     *
     * 为什么写在这一层（2026-12-07，NYCD-167）：这句话是**唯一**在连接过程中告诉用户
     * "现在在拨哪条路"的地方，而它以前由 Activity 拼、没有单测。现场看到的是
     * `正在建立会话通道：192.168.110.228:7812（直连）…` —— 一条已被判定跨链路的地址
     * 照样写着「直连」，用户等多久都等不到画面。
     *
     * 现在每个后缀都对应一个**事实**：
     *   * 「（直连）」= 本机有一块网卡与候选同网段（[CandidateRouting.Plan.directConfirmed]）；
     *   * 「（直连未确认，同时准备中继 …）」= 判不出来（主机名），两条腿一起拨；
     *   * 「（中继；直连不可能：候选 … 不在本机网段）」= 判定跨链路，直连一个包都不发。
     */
    fun plannedTarget(plan: SessionPath.Plan): String = when (plan) {
        is SessionPath.Plan.DirectFirst -> {
            val target = "${plan.target.addr}:${plan.target.port}"
            val relay = plan.relayFallback
            when {
                relay == null && plan.directConfirmed -> "$target（直连）"
                relay == null -> "$target（直连，未确认）"
                plan.directConfirmed -> "$target（直连，同时准备中继 ${relay.addr}:${relay.port}）"
                else -> "$target（直连未确认，同时准备中继 ${relay.addr}:${relay.port}）"
            }
        }
        is SessionPath.Plan.RelayFirst ->
            "${plan.endpoint.addr}:${plan.endpoint.port}（中继；直连不可能：候选 " +
                "${plan.target.addr}:${plan.target.port} 不在本机网段）"
        is SessionPath.Plan.Unreachable -> ""
    }

    /** 两条腿一起拨的那一刻：用户要看到"同时在准备中继"，而不是以为自己在白等直连。 */
    fun racing(direct: String, relay: String): String =
        "正在尝试直连 $direct、同时准备中继 $relay…"

    /** 候选已判定跨链路：直连一个包都不发，中继立刻开拨。 */
    fun relayFirst(direct: String, relay: String): String =
        "正在准备中继 $relay（直连不可能：候选 $direct 不在本机网段）…"

    /** 直连这条腿输了：原因必须原样写出来，不许只说"连接失败"。 */
    fun directFailed(direct: String, relay: String, reason: String): String =
        "直连 $direct 不通（${oneLine(reason)}）→ 已切中继 $relay…"

    fun punchTrying(target: String): String = "正在尝试打洞（同链路最好的一条路）：$target…"

    fun punchFailed(reason: String): String =
        "打洞没成（${oneLine(reason)}）→ 改拨直连/中继…"

    /**
     * 打洞没成、这次也没有中继后备：下一步就是普通直连（COL-259）。
     *
     * 没有这一句，界面会一直停在「打洞通道上的会话没成」而实际上已经在拨 TCP —— 用户看到的
     * 字必须对应正在发生的那件事。
     */
    fun punchToDirect(direct: String, reason: String): String =
        "打洞通道没成（${oneLine(reason)}）→ 改试普通直连 $direct…"

    /**
     * 打洞没成、并且这次有中继授权时的那一句（COL-243）。
     *
     * 为什么要单独一句：打洞用完自己的预算之后，用户看到的字必须**换**一次 —— 上一句是
     * 「正在尝试打洞」，若不换，他没法知道已经在改走中继了（现场就是一直停在那句上）。
     */
    fun relayAfterPunch(relay: String): String = "打洞没成 → 正在通过中继连接 $relay…"

    fun punchAfterRelayFailed(relay: String, e: Throwable): String =
        "中继 $relay 不通（${oneLine(e.javaClass.simpleName + ": " + (e.message ?: ""))}）→ 改试打洞…"

    /** 两条腿都不通：把每条腿的原因都摆出来（只写"连接失败"等于把排查工作丢回给用户）。 */
    fun allLegsFailed(direct: String, relay: String, steps: List<String>): String =
        "直连 $direct 与中继 $relay 都不通（${steps.joinToString("；") { oneLine(it) }}）"

    /**
     * 连上之后的那一行：**实际**走的是哪条路、rtt 是多少。
     *
     * rtt 只写真的量到的那个：打洞有自己的一跳 RTT；中继与信令共享入口，用信令往返；
     * 直连在会话层没有测量点，就明写"未测量"—— 拿一个别的数字冒充它，正是这一批要修的病。
     */
    fun connectedLine(viaPunch: Boolean, viaRelay: Boolean, target: String, rttMs: Long?): String {
        val path = when {
            viaPunch -> "打洞"
            viaRelay -> "中继"
            else -> "直连"
        }
        val rtt = rttMs?.takeIf { it > 0 }?.let { "（rtt ${it} ms）" } ?: "（rtt 未测量）"
        return "已连上：$path $target$rtt"
    }

    private fun oneLine(text: String): String =
        text.replace('\n', ' ').replace('\r', ' ').trim()

    /**
     * 身份/策略类失败的标记：这些错误**不许**被翻译成"网络不通"（NYCD-34 的老病）。
     * 调用方对它们有更精确的处置文案（清 pin、换码、点继续），这里只负责原样交还。
     */
    private val SECURITY_MARKERS = listOf(
        "TLS_PIN_MISMATCH",
        "TLS_IDENTITY_CHANGED",
        "TLS_CHAIN_INCOMPLETE",
        "TLS_CERT_EXPIRED",
        "TLS_CERT_NOT_YET_VALID",
        "SRP",
        "AUTH_FAILED",
        "PAIR_CODE",
        "配对码",
    )

    /** [LegDeadline.Expired] 的机器标记：它说的是「本端没等到」，与 pin/对端拒绝完全不同。 */
    private const val DEADLINE_MARKER = "reason=channel_deadline"

    /**
     * 失败里带着「本端预算到点」的结构化事实时，用户看到的那一句；否则 null（交给 [failureHint]）。
     *
     * 为什么要这一层：硬预算的事实**可以藏在 cause 链里**（交接超时被转成字符串之后，改拨的腿再
     * 失败，[ChannelDeadlineFailure] 把 `Expired` 放回 cause）。判断「这次到底算什么」不许写在
     * Activity 里 —— 那里没法单测，而写错的代价就是现场那句假 pin 诊断。
     */
    fun channelDeadlineText(
        e: Throwable,
        target: String,
        direct: Boolean?,
        wasBackgrounded: Boolean,
    ): String? = e.findCause<LegDeadline.Expired>()?.let {
        channelDeadlineHint(it, target, direct, wasBackgrounded)
    }

    /**
     * 连接失败那一句话的输入（COL-259）：Activity 只负责填这张表。
     *
     * 做成一个参数而不是六个：`MainActivity` 里那段 catch 已经挤了阶段、路径、文案三件事，
     * 再摊开六个参数既过不了 lint 的阈值，也让「口径」散在调用点。
     */
    data class FailureContext(
        val stage: ConnectStage,
        val detail: String,
        val target: String,
        val direct: Boolean?,
        val wasBackgrounded: Boolean,
    )

    /**
     * 连接失败时用户看到的整句话。
     *
     * 三条口径，优先级从高到低：
     *   1. 最终失败的 cause 链里就是本端预算到点 → [channelDeadlineHint]（超时口径）；
     *   2. 否则走 [failureHint]（阶段化的网络诊断），认不出来才用兜底句；
     *   3. 若这一腿之前有超时被记成**补充事实**（suppressed：比如打洞 8 秒用完、随后直连被拒），
     *      就在主句后面补一行，**不抢主因、也不报那条腿的毫秒数**（PR #5 review）。
     */
    fun failureText(e: Throwable, ctx: FailureContext): String {
        val primary = e.findCause<LegDeadline.Expired>()
        if (primary != null) {
            return channelDeadlineHint(primary, ctx.target, ctx.direct, ctx.wasBackgrounded)
        }
        val main = failureHint(ctx.stage, ctx.detail, ctx.target, ctx.direct) ?: "连接失败：${ctx.detail}"
        val secondary = e.suppressed.filterIsInstance<LegDeadline.Expired>().firstOrNull() ?: return main
        return "$main（补充：${legName(secondary.stage)}那条腿是超时没成的，不是这次失败的主因）"
    }

    /** 这一腿在界面里的叫法（与 [LegDeadline] 的 stage 常量一一对应）。 */
    fun legName(stage: String): String =
        if (stage == LegDeadline.STAGE_PUNCH_HANDOFF) "打洞交接" else "打洞"

    /**
     * 会话通道的硬预算到点（COL-259）。
     *
     * 现场（0.5.11，局域网直连，连接过程中切到别的 App）报的是
     * `连接失败：超过 5000ms 没有结果（这次用的是服务器列表里那一条的 pin…）`——
     * 5000ms 是**本端** `LegDeadline` 的预算，那次一次 pin 校验都没走到；把原因写成 pin，
     * 用户会去列表里改那个 64 位 hex，而真正该做的是把 App 留在前台再试一次。
     *
     * @param wasBackgrounded 这次连接期间 App 退到过后台：这是「本端被系统挂起」的**事实**，
     *   没有它就只能说「对端没回应」，把原因推给一台可能完全正常的机器。
     */
    fun channelDeadlineHint(
        expired: LegDeadline.Expired,
        target: String,
        direct: Boolean?,
        wasBackgrounded: Boolean,
    ): String = channelTimeoutText(expired.stage, expired.budgetMs, target, direct, wasBackgrounded)

    private fun channelTimeoutText(
        stage: String?,
        budgetMs: Long?,
        target: String,
        direct: Boolean?,
        wasBackgrounded: Boolean,
    ): String {
        val where = target.trim().ifEmpty { "对端" }
        val leg = stage?.let { "（${legName(it)}）" } ?: ""
        val waited = budgetMs?.let { "${it}ms 内 " } ?: "在预算内"
        val head = "建立会话通道超时$leg：${waited}$where 没有回应"
        return when {
            wasBackgrounded ->
                "$head —— 这次连接期间 App 退到过后台，进程可能被系统挂起、握手停在原地。" +
                    "保持 App 在前台再点一次连接。"
            direct == false -> "$head。保持 App 在前台重连，或稍后再试：中继那边可能正忙。"
            else ->
                "$head。保持 App 在前台再点一次连接；连续出现就确认被控端还在等待连接" +
                    "（它一次只服务一条会话）。"
        }
    }

    /**
     * 失败时那一行：**路径写进句子里**。
     *
     * 为什么不能只写 `失败于：${stage.label}`：`connectStage` 是整页共用的一个字段，
     * 上一次服务器模式留下的「连接信令服务器」会留在那儿 —— 于是直连失败会报「失败于：
     * 连接信令服务器」，用户跑去查一台根本没参与的服务器（2026-12-09 实测撞到）。
     */
    fun failureStatus(stage: ConnectStage, direct: Boolean?): String = when {
        direct == true -> "失败于：" + stage.label + "（直连）"
        direct == false -> "失败于：" + stage.label + "（中继）"
        stage == ConnectStage.SIGNALING -> "失败于：" + stage.label + "（服务器模式）"
        else -> "失败于：" + stage.label
    }

    /** 连接中那一行（有目标地址时带上，用户据此核对"连的是哪台"）。 */
    fun progress(stage: ConnectStage, target: String?): String {
        val where = target?.trim()?.takeIf { it.isNotEmpty() }
        return if (where == null) "正在${stage.label}…" else "正在${stage.label}：$where…"
    }

    /**
     * 把底层异常原文翻成「下一步做什么」。
     *
     * @param stage 失败时停在的那一级；同一句 `timed out` 在信令、直连、中继三处是三种处置。
     * @param direct true = 直连候选；false = 中继；null = 还不知道（信令阶段）。
     * @return null = 认不出来的失败，或身份类失败（调用方自己的文案更准），不要在这里猜。
     */
    fun failureHint(
        stage: ConnectStage,
        detail: String?,
        target: String,
        direct: Boolean?,
    ): String? {
        val text = detail.orEmpty()
        if (text.isBlank()) return null
        if (SECURITY_MARKERS.any { text.contains(it, ignoreCase = true) }) return null
        val lower = text.lowercase()
        val where = target.trim().ifEmpty { "对端" }
        // 硬预算到点先判：它的原文里没有 "timed out"，落到下面的分支只会得到「认不出来」，
        // 而调用方在「认不出来」时会给句子贴一段 pin 诊断（COL-259 现场就是这句话）。
        if (lower.contains(DEADLINE_MARKER)) {
            return channelTimeoutText(null, null, where, direct, wasBackgrounded = false)
        }
        val refused = lower.contains("econnrefused") || lower.contains("connection refused")
        val timeout = lower.contains("timed out") || lower.contains("timeout") ||
            lower.contains("failed to connect to")
        val unreachable = lower.contains("unreachable") || lower.contains("no route") ||
            lower.contains("ehostunreach") || lower.contains("enetunreach")
        val handshake = lower.contains("sslhandshake") || lower.contains("handshake")
        // 对端在握手期关链必须先于 handshake 判：`SSLHandshakeException: connection closed`
        // 里也有 "sslhandshake"，归进「对端可能不是被控端」会把人引去改端口（NYCD-202）。
        val closed = lower.contains("connection closed") || lower.contains("connection reset") ||
            lower.contains("econnreset") || lower.contains("broken pipe") || lower.contains("eofexception")
        // 直连失败回落中继后，调用方仍以为"这一跳是直连"；错误码里写着 RELAY_ 就说明
        // 真正失败的是中继那一跳，不能让用户去查自家的 WiFi。
        val relayFailure = lower.contains("relay_")
        return when {
            refused && stage == ConnectStage.SIGNALING ->
                "连不上信令服务器 $where（连接被拒绝）：确认地址与端口填对、服务器已启动。" +
                    "这里要填信令服务器地址，不是被控端 IP。"
            refused ->
                "被控端 $where 没有在监听这个端口（连接被拒绝）：它可能已经退出，或换了端口。"
            closed ->
                "已经连上 $where，但它在握手时关闭了连接（不是配对码错，也不是超时）：" +
                    "可能是被控端刚结束上一条会话、还没回到等待状态 —— 等一两秒再试；" +
                    "连续出现请看被控端日志的 session.done / serve_session_end。"
            // 握手失败排在超时前面：JSSE 的握手超时也带 "timed out"，但处置是「对端不是被控端」。
            handshake ->
                "已经连上 $where，但 TLS 没握上手：对端可能不是被控端（端口填成了别的服务），" +
                    "或两端版本不匹配。"
            (timeout || unreachable) && stage == ConnectStage.SIGNALING ->
                "连不上信令服务器 $where（超时）：确认地址与端口填对、手机与它在同一网络。" +
                    "这里要填信令服务器地址，不是被控端 IP。"
            (timeout || unreachable) && (direct == false || relayFailure) ->
                "中继 $where 没有应答（超时）：确认被控端仍然在线；回到 WiFi 后重连，或稍后再试。"
            (timeout || unreachable) && direct == true ->
                "被控端 $where 没有应答：确认它还在等待连接、手机和它在同一个 WiFi。" +
                    "被控端一次只服务一条会话 —— 另一台设备正连着它时，等对方断开后再连。"
            timeout || unreachable ->
                "连不上 $where（超时）：确认地址与端口，以及两端在同一网络。"
            else -> null
        }
    }
}
