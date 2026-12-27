package com.nycdesk.app.net

import android.util.Log
import com.nycdesk.app.protocol.Candidate
import java.io.IOException
import java.net.Socket

/**
 * 会话通道的**产品建链**：判定 → 拨号 → 配对码认证，一个入口。
 *
 * 为什么要从 `MainActivity` 里搬出来：用户报的「空 pin + 只输配对码连不上」根因不在下层——
 * [SessionClient] 与 native 早就支持（v1.19），而是 Activity 里那条建链代码**没把配对码
 * 交给 [SessionClient]**，于是空 pin 落进"没有身份"的明文分支、被真宿主拒掉。那段代码
 * 依赖 `android.*`，JVM 单测跑不到，所以同一类接线错误可以在测试全绿的情况下重新出现。
 *
 * 搬到这里之后：
 *   * 判定与拨号在**一处**，[SessionTransport.decide] 拿到的配对码就是 [SessionClient] 拿到的那个；
 *   * 这一段只依赖 [SessionClient] / [SessionTransport] / [SessionRoute]（都是纯 Kotlin），
 *     单测可以用真 TLS 服务端把「空 pin + 正确配对码」整条路跑一遍。
 *
 * Activity 只剩取值（输入框、intent、DevTrust）与界面状态，接线错了编译器先不答应。
 */
object SessionChannel {

    private const val TAG = "nycdesk"

    /**
     * 本端**拒绝**建立会话（没有 pin 也没有码）。
     *
     * 单独一个类型而不是裸 [IOException]：调用方要靠它把 `auth mode=refused` 这行审计
     * 与"连不上（网络/超时）"分开——那条区分是 NYCD-34/NYCD-40 攒下来的规矩。
     */
    class RefusedException(message: String) : IOException(message)

    /** 建好的一条会话，连同"它凭什么算可信"的那行字。 */
    class Opened(
        val client: SessionClient,
        val label: String,
        val route: SessionRouteKind,
        /** 常驻未加密标识；只有调试明文那条非空。 */
        val badge: String?,
        /** SRP 的结果；null = 本次没有码，没跑。 */
        val srp: SessionClient.SrpResult?,
        /**
         * 回落事实：可直连的候选先拨了、没通，才用中继。null = 这次没发生回落。
         *
         * 单独一个字段而不是拼进 [label]：面板那行要能说「直连失败→中继」，
         * 而 [label] 说的是"这一跳加密到哪一档"。两件事分开，界面才能各放各的位置。
         */
        val fallback: String? = null,
        /** 本次选路的竞速事实（`path=raced winner=relay elapsed_ms=418 leg=…`），没有竞速时为 null。 */
        val raced: String? = null,
    )

    /**
     * 中继那条腿的让位窗口。
     *
     * 同网段直连一个 RTT 就通（个位数毫秒），300 ms 之后才轮到中继，于是**局域网连接一个
     * 中继包都不会多发**；反过来，一条注定不通的直连在 300 ms 内不会赢，中继这时已经在
     * 拨了 —— 用户等的是"中继接上的时间"，而不是"直连超时 + 中继接上"。
     *
     * 这个数不是拍出来的：直连那侧的 TCP 预算是 2 s（[CandidateRouting.LAN_DIAL_TIMEOUT_MS]），
     * 300 ms 只是它的 15%，而中继 TCP + 前导实测在 1 s 内；把它压到 0 会让每次局域网连接
     * 都在服务器上多挂一条半开的中继会话（被控端单会话），放大到 2 s 又会让"直连不通"的
     * 用户多等将近一个预算。
     */
    const val RELAY_HEAD_START_MS = 300L

    /**
     * 打洞阶段的总预算（COL-243，Captain 定的 8 秒）。
     *
     * 打洞那条腿里串着 STUN 候选链、端点交换、打洞状态机、可靠流首片 —— 每一段都有自己的
     * 预算，合起来却没有上限。现场因此停在「正在尝试打洞」一直到用户放弃。到点就判这条腿
     * 没成，改拨中继，界面**必须**换一句话（见 [ConnectProgress.relayAfterPunch]）。
     */
    const val PUNCH_BUDGET_MS = 8_000L

    /**
     * 洞打通之后，会话握手最多再等多久（COL-243）。
     *
     * "探测一来一往"不等于"这条流能用"：现场打洞宣布成功之后，同一条通道上的会话 TLS 整整
     * 10 秒一条记录都收不到。这里给一个比一次握手预算短得多的窗口 —— 真能用的路径，对端的
     * 第一片在一个 RTT 内就到了；收不到就是这条流不成立，改拨中继。
     */
    const val PUNCH_HANDOFF_MS = 5_000L

    /**
     * 判定并建立会话通道。
     *
     * @param pairingCode 本次会话**真的会拿去跑 SRP-6a** 的码（`null` = 没有码）。
     *   它同时交给 [SessionTransport.decide]（决定"空 pin 能不能放行"）与 [SessionClient]
     *   （决定"走 TLS 还是明文"），两处拿的必须是同一个值——分开传是这条链路的原始缺陷。
     *
     * 失败时抛出的异常按安全口径分类：身份类（无 pin 无码、pin 不符、SRP 失败）直接冒出，
     * 不进任何重试（见 `SessionClient.connect` 的注释）。
     */
    fun open(
        candidate: Candidate,
        configuredPins: List<String>,
        typedPin: String,
        fromLookup: String?,
        pairingCode: String?,
        allowPlaintext: Boolean,
        relay: RelayEndpoint? = null,
        /**
         * 直连那一段 TCP 的建连预算（见 [SessionClient.connectTimeoutMs]）。
         * 由调用方按候选的可达性给出：局域网直连 2s，公网直连保持既有 6s。
         */
        directConnectTimeoutMs: Int = CandidateRouting.WAN_DIAL_TIMEOUT_MS,
        /** 打洞参数；null = 这次不试打洞（既有路径一行未改）。 */
        udpOffer: P2pChannel.Offer? = null,
        /** 中继候选链（广告地址 → 本次会话已验证的信令入口）；空 = 只拨授权里的地址。 */
        relayTargets: List<RelayTargets.Candidate> = emptyList(),
    ): Opened {
        val decision = decide(
            configuredPins, typedPin, allowPlaintext, fromLookup, pairingCode,
        )
        if (decision.mode == SessionTransport.Mode.PlaintextDev) {
            Log.w(TAG, "会话通道明文：调试开关显式打开（仅联调），界面会常驻未加密标识")
        }
        val client = if (decision.mode == SessionTransport.Mode.Tls) {
            connectPinned(decision.pins, candidate, relay, directConnectTimeoutMs, udpOffer, relayTargets)
        } else {
            // 空 pin + 有码：TLS 不钉身份，身份交给 SRP。码在这里交给客户端——这条参数
            // 就是"产品路径到底会不会用配对码认证"的唯一事实来源。
            newClient(decision, pairingCode, candidate, relay, directConnectTimeoutMs, udpOffer, relayTargets)
                .also { it.connect() }
        }
        return finish(decision, pairingCode, candidate, client, null)
    }

    /**
     * 按 [SessionPath.Plan] 建链：**可并行的腿同时开拨**，谁先能跑字节用谁。
     *
     * 三条腿的取舍（2026-12-07，NYCD-167）：
     *   * **打洞**只在"直连可能成立"时先试一次：它是同链路最好的那条路（NYCD-166 已打通），
     *     而它要在被控端的 accept 循环里跑最多 3 s —— 对一条**已判定跨链路**的候选先打洞，
     *     等于把中继接上的时间推迟到打洞预算之后。跨链路时这一步整个跳过（日志留
     *     `punch=skipped reason=relay-first`），中继立刻开拨。
     *   * **直连 vs 中继**：[PathRace] 同时开，中继让位 [RELAY_HEAD_START_MS]。局域网直连
     *     在窗口内就赢了（中继一个包不发）；一条注定不通的直连赢不了，中继在 300 ms 后
     *     已经在接。
     *   * **失败留原因**：直连失败的类型与原文进 [PathRace.Step]，界面据此写
     *     「直连不通（原因）→ 已切中继」，而不是把一次超时说成"连接失败"。
     *
     * 回落的三个约束照旧：
     *   1. 只有 [SessionPath.isConnectivityFailure] 白名单里的失败才换腿（身份类错误不换路再试：
     *      换了也一样失败，还会把「身份变了」洗成「直连偶发不通」）；
     *   2. 回落必须留痕：日志一行 `path=direct→relay reason=…`，界面拿到 [Opened.fallback]；
     *   3. 没有后备票据（服务器没配中继 / 票据过期或残缺）时，直连的失败原样抛出 ——
     *      那才是"这次真的连不上"。
     */
    fun openPlanned(
        plan: SessionPath.Plan,
        configuredPins: List<String>,
        typedPin: String,
        fromLookup: String?,
        pairingCode: String?,
        allowPlaintext: Boolean,
        /** 打洞参数；null = 这次不试打洞（既有路径一行未改）。 */
        udpOffer: P2pChannel.Offer? = null,
        /** 中继候选链（[RelayTargets.chain]）；只有走中继那两支用它。 */
        relayTargets: List<RelayTargets.Candidate> = emptyList(),
        /** 过程文案（选路竞速的每一步）；null = 不关心。 */
        onProgress: ((String) -> Unit)? = null,
    ): Opened {
        if (plan is SessionPath.Plan.Unreachable) throw IOException(plan.reason)
        val decision = decide(configuredPins, typedPin, allowPlaintext, fromLookup, pairingCode)
        if (decision.mode == SessionTransport.Mode.Refused) {
            throw RefusedException(decision.error ?: "会话通道没有可信身份")
        }
        if (decision.mode == SessionTransport.Mode.Deferred) {
            throw IOException("会话通道身份尚未判定：连接时缺少 lookup 结果")
        }
        // 明文是联调口径：没有身份可校验，也就没有"哪条腿更可信"的取舍，保持旧顺序。
        // 多 pin（轮换期）同样走旧顺序：竞速只跑一条腿的 TLS，换 pin 要重拨，收益为零。
        if (decision.mode == SessionTransport.Mode.PlaintextDev ||
            (decision.mode == SessionTransport.Mode.Tls && decision.pins.size > 1)
        ) {
            return openPlannedSequential(plan, decision, pairingCode, udpOffer, relayTargets, onProgress)
        }
        return when (plan) {
            is SessionPath.Plan.Unreachable -> throw IOException(plan.reason)
            is SessionPath.Plan.RelayFirst -> relayFirst(plan, decision, pairingCode, udpOffer, relayTargets, onProgress)
            is SessionPath.Plan.DirectFirst -> directFirst(plan, decision, pairingCode, udpOffer, relayTargets, onProgress)
        }
    }

    /**
     * 跨链路候选：中继立刻开拨，**打洞同时提交**（2026-12-07，NYCD-170）。
     *
     * NYCD-167 的时候这里是二选一：跨链路一律不提交 punch_offer。理由是被控端把打洞跑在
     * **唯一**的 accept 循环上——只要收到 offer，中继票在 3 秒预算内一次都不会被取，而用户
     * 等的是中继接上。170 把被控端改成"打洞占自己的线程、等待线程照常取票"，这条理由
     * 消失了：两条腿现在可以同时跑，谁先成谁上。
     *
     * 仍然保留的三条：
     *   * **中继不让位**：这里没有给打洞让出窗口（[PathRace.Attempt.headStartMs] = 0 是给
     *     中继的），中继是兜底，它一接上就出画面；
     *   * **先到先用，中继到手就不切换**：打洞晚 1 秒成功也不切 —— 已经出画面了就不再抖一次；
     *   * **打洞失败永远不是这次连接的失败**：两条腿都只是拨号（身份校验在 [finish] 里），
     *     所以 [PathRace.run] 的 isFatal 一律 false；真正的身份类错误照旧由 [finish] 上抛。
     */
    private fun relayFirst(
        plan: SessionPath.Plan.RelayFirst,
        decision: SessionTransport.Decision,
        pairingCode: String?,
        udpOffer: P2pChannel.Offer?,
        relayTargets: List<RelayTargets.Candidate>,
        onProgress: ((String) -> Unit)?,
    ): Opened {
        val directLabel = "${plan.target.addr}:${plan.target.port}"
        val relayLabel = "${plan.endpoint.addr}:${plan.endpoint.port}"
        onProgress?.invoke(ConnectProgress.relayFirst(directLabel, relayLabel))
        val relayClient = newClient(
            decision, pairingCode, plan.target, plan.endpoint, plan.dialTimeoutMs, udpOffer, relayTargets,
        )
        // 打洞跑在**另一条**客户端实例上：`viaRelay` 是每条腿自己的事实，合用一个实例会让
        // "中继那条腿拨过"污染赢家的路线判定（面板会把一条 UDP 会话写成"中继"）。
        val punchClient = udpOffer?.let {
            newClient(decision, pairingCode, plan.target, null, plan.dialTimeoutMs, udpOffer, relayTargets)
        }
        val attempts = buildList {
            // 中继排第一：两条腿都失败时 [PathRace.Failed.cause] 取的是最后一条腿的错误，
            // 而用户该看到的失败原因是"中继为什么没接上"，不是"打洞为什么没打通"。
            add(PathRace.Attempt(PathRace.Leg.Relay) { relayClient.openLeg(PathRace.Leg.Relay) })
            if (punchClient != null) {
                add(
                    PathRace.Attempt(PathRace.Leg.Punch) {
                        // 只有这条腿**真的开拨**才打这一行：让位窗口里被跳过时不谎报"已提交"。
                        Log.i(TAG, "punch=submitted candidate=$directLabel relay=$relayLabel")
                        punchClient.openLeg(PathRace.Leg.Punch)
                    },
                )
            }
        }
        val won = try {
            PathRace.run(
                attempts = attempts,
                isFatal = { false },
                close = { socket -> runCatching { socket.close() } },
            )
        } catch (e: PathRace.Failed) {
            throw IOException(
                ConnectProgress.allLegsFailed(directLabel, relayLabel, e.steps.map { it.line() }),
                e.cause,
            )
        }
        Log.i(TAG, won.summary())
        val client = if (won.leg == PathRace.Leg.Punch) punchClient ?: relayClient else relayClient
        return finish(decision, pairingCode, plan.target, client, won.value, raced = won.summary())
    }

    /** 同链路（或判不出来）的候选：先打洞，再让直连与中继并拨。 */
    private fun directFirst(
        plan: SessionPath.Plan.DirectFirst,
        decision: SessionTransport.Decision,
        pairingCode: String?,
        udpOffer: P2pChannel.Offer?,
        relayTargets: List<RelayTargets.Candidate>,
        onProgress: ((String) -> Unit)?,
    ): Opened {
        val target = plan.target
        val directLabel = "${target.addr}:${target.port}"
        var directClient = newClient(
            decision, pairingCode, target, null, plan.dialTimeoutMs, udpOffer, relayTargets,
        )
        var punchFailure: String? = null
        // 最后一次用光本端预算的是哪一跳（COL-259）：它是结构化事实，最终失败时要跟着走，
        // 不能只剩下 `punchFailure` 里那一句字符串。
        var lastExpired: LegDeadline.Expired? = null
        if (udpOffer != null) {
            onProgress?.invoke(ConnectProgress.punchTrying(directLabel))
            // 打洞这条腿有**总预算**（COL-243）：没有它，任何一段卡住都让界面永远停在
            // 「正在尝试打洞」，而下面改拨中继的那几行一次都走不到。
            val punched = runCatching {
                LegDeadline.await(PUNCH_BUDGET_MS, LegDeadline.STAGE_PUNCH, {
                    directClient.openLeg(PathRace.Leg.Punch)
                }) { it.close() }
            }
            if (punched.isSuccess) {
                // 洞通了、但流上的会话可能还是不成立（对端不开口 / 握手没成）。同样有预算：
                // 一条打不通的流不许把等待拖成"没有进展也没人接手"。
                val opened = runCatching {
                    LegDeadline.await(PUNCH_HANDOFF_MS, LegDeadline.STAGE_PUNCH_HANDOFF, {
                        finish(
                            decision,
                            pairingCode,
                            target,
                            directClient,
                            punched.getOrThrow(),
                            raced = "path=punch winner=punch",
                        )
                    }) { it.client.close() }
                }
                if (opened.isSuccess) return opened.getOrThrow()
                val failure = opened.exceptionOrNull()!!
                // 身份类失败换路也一样失败（NYCD-34 的老病），只有连接类才允许改拨中继。
                if (!SessionPath.isConnectivityFailure(failure)) throw failure
                lastExpired = failure as? LegDeadline.Expired
                punchFailure = punchFailureText(failure)
                Log.w(TAG, "punch handoff failed: ${failure.javaClass.simpleName}: ${failure.message}")
            } else {
                val cause = punched.exceptionOrNull()
                lastExpired = cause as? LegDeadline.Expired
                punchFailure = punchFailureText(cause, directClient.udpFallbackLine)
            }
            onProgress?.invoke(ConnectProgress.punchFailed(punchFailure))
            // 旧实例身上可能还挂着一条卡在打洞里的 socket：直连那条腿换一个新实例，
            // 免得两个线程同时用一个客户端（"一次会话一次握手"的前提是每条腿各有一个实例）。
            directClient = newClient(
                decision, pairingCode, target, null, plan.dialTimeoutMs, udpOffer, relayTargets,
            )
        }
        val grant = plan.relayFallback
        if (grant == null) {
            // 打洞没成、又没有中继后备：接下来拨的是普通 TCP 直连，界面必须换一句说清
            // （COL-259：到这一步界面还停在「打洞通道上的会话没成」，用户不知道路已经换了）。
            punchFailure?.let { onProgress?.invoke(ConnectProgress.punchToDirect(directLabel, it)) }
            return try {
                val raw = directClient.openLeg(PathRace.Leg.Direct)
                finish(
                    decision,
                    pairingCode,
                    target,
                    directClient,
                    raw,
                    redial = { directClient.openLeg(PathRace.Leg.Direct) },
                )
            } catch (e: Exception) {
                // 交接刚用光本端预算、这条直连也没成：说出「这次是本端超时」，而不是一句普通连不上。
                throw deadlineOrFinal(e, lastExpired)
            }
        }
        val relayLabel = "${grant.addr}:${grant.port}"
        val relayClient = newClient(
            decision, pairingCode, target, grant, plan.dialTimeoutMs, udpOffer, relayTargets,
        )
        // 打洞已经花过时间了：这一句必须换成"正在通过中继连接"，而不是继续给用户看
        // "正在尝试打洞"（COL-243 现场就是这么停住的）。
        onProgress?.invoke(
            if (punchFailure != null) {
                ConnectProgress.relayAfterPunch(relayLabel)
            } else {
                ConnectProgress.racing(directLabel, relayLabel)
            },
        )
        val won = try {
            PathRace.run(
                attempts = listOf(
                    PathRace.Attempt(PathRace.Leg.Direct) { directClient.openLeg(PathRace.Leg.Direct) },
                    PathRace.Attempt(PathRace.Leg.Relay, RELAY_HEAD_START_MS) {
                        relayClient.openLeg(PathRace.Leg.Relay)
                    },
                ),
                isFatal = { !SessionPath.isConnectivityFailure(it) },
                close = { socket -> runCatching { socket.close() } },
            )
        } catch (e: PathRace.Failed) {
            // 两条都不通：把**每条腿的原因**都带上，界面才分得清"直连不通"与"中继也不通"。
            val allFailed = IOException(
                ConnectProgress.allLegsFailed(directLabel, relayLabel, e.steps.map { it.line() }),
                e.cause,
            )
            throw deadlineOrFinal(allFailed, lastExpired)
        }
        Log.i(TAG, won.summary())
        val directFailure = won.step(PathRace.Leg.Direct)?.takeIf { it.event == "failed" }
        val directReason = directFailure?.detail ?: "直连没有先接上"
        if (won.leg == PathRace.Leg.Relay) {
            onProgress?.invoke(ConnectProgress.directFailed(directLabel, relayLabel, directReason))
        }
        val client = if (won.leg == PathRace.Leg.Relay) relayClient else directClient
        // 打洞跑在直连那个实例上：赢的是中继时要把那行失败搬过来，否则界面说不出打洞为什么没成。
        client.noteUdpFallback(punchFailure)
        val fallback = if (won.leg == PathRace.Leg.Relay) {
            "$directLabel 不通（${shortReason(directReason)}）"
        } else {
            null
        }
        try {
            return finish(
                decision,
                pairingCode,
                target,
                client,
                won.value,
                fallback = fallback,
                raced = won.summary(),
                // 只有直连那条腿能换新 TCP 重试 1.2；中继票据一次性，重拨只会拿到 replay。
                redial = if (won.leg == PathRace.Leg.Direct) {
                    { directClient.openLeg(PathRace.Leg.Direct) }
                } else {
                    null
                },
            )
        } catch (e: Exception) {
            // 直连赢了传输、但会话 TLS 没成：只有连接类失败才换中继。中继那条腿若已经拨过
            // 又让位，票据是一次性的，**不重拨**（重拨只会拿到 bad_token，把真原因盖掉）。
            val relayAlreadyDialed = won.step(PathRace.Leg.Relay)?.event in setOf("started", "abandoned")
            if (won.leg != PathRace.Leg.Direct || relayAlreadyDialed || !SessionPath.isConnectivityFailure(e)) {
                throw deadlineOrFinal(e, lastExpired)
            }
            Log.w(TAG, SessionPath.fallbackLine(directLabel, relayLabel, e))
            onProgress?.invoke(ConnectProgress.directFailed(directLabel, relayLabel, e.toString()))
            val raw = relayClient.openLeg(PathRace.Leg.Relay)
            return finish(
                decision,
                pairingCode,
                target,
                relayClient,
                raw,
                fallback = "$directLabel 不通（${e.javaClass.simpleName}）",
                raced = won.summary(),
            )
        }
    }

    /** 打洞/交接失败在过程文案里怎么叫（`Expired` 要说清是哪条腿、多少毫秒的预算）。 */
    private fun punchFailureText(failure: Throwable?, udpFallbackLine: String? = null): String {
        if (failure !is LegDeadline.Expired) return udpFallbackLine ?: failure?.toString().orEmpty()
        val leg = if (failure.stage == LegDeadline.STAGE_PUNCH_HANDOFF) "打洞交接" else "打洞"
        return "$leg ${failure.budgetMs}ms 没有结果（stage=${failure.stage} reason=punch_deadline）"
    }

    /**
     * 交接那一跳用光本端预算之后，最终仍然失败：把「这次是超时」的结构化信息带出去（COL-259）。
     *
     * 为什么需要它：交接的 `Expired` 被转成 `punchFailure` 字符串后就不再是类型，改拨的腿再失败时
     * 界面只拿到一个普通 socket 异常 —— 专用文案（`ConnectProgress.channelDeadlineHint`）永远不触发，
     * 用户看到的还是兜底句。包一层之后 `findCause<LegDeadline.Expired>()` 仍找得到（stage + 实际预算），
     * message 保留**最终那条腿**的原文，原失败留在 suppressed 里。
     *
     * 只给**连接类、且本身就是「等不到回应」**的失败换口径（两条都是白名单）：
     *   * 配对码/SRP/协议类失败：换条路还会一样失败，改写成「超时」= NYCD-34 的老病；
     *   * 明确拒绝/路由不通：对方回了话，主因是它，句子要照实说（PR #5 review）。
     */
    internal fun deadlineOrFinal(e: Exception, expired: LegDeadline.Expired?): Exception {
        if (expired == null) return e
        if (!SessionPath.isConnectivityFailure(e)) return e
        if (SessionPath.isTimeoutFailure(e)) return ChannelDeadlineFailure(expired, e)
        // 明确拒绝/路由不通：主因是对方回了话（端口没开、进程没了），不是那条预算。
        // 把「这一腿曾超时」挂成**补充事实**（suppressed，不进 cause 链），不抢主因。
        if (e.suppressed.none { it === expired }) e.addSuppressed(expired)
        return e
    }

    /** `java.net.ConnectException: Connection refused` → `ConnectException`（面板只放类型）。 */
    private fun shortReason(detail: String): String =
        detail.substringBefore(':').substringAfterLast('.').ifBlank { "连接失败" }

    /** 明文与多 pin 的旧顺序（一条腿一条腿来），保留原语义。 */
    private fun openPlannedSequential(
        plan: SessionPath.Plan,
        decision: SessionTransport.Decision,
        pairingCode: String?,
        udpOffer: P2pChannel.Offer?,
        relayTargets: List<RelayTargets.Candidate>,
        onProgress: ((String) -> Unit)?,
    ): Opened = when (plan) {
        is SessionPath.Plan.Unreachable -> throw IOException(plan.reason)
        is SessionPath.Plan.RelayFirst -> {
            onProgress?.invoke(
                ConnectProgress.relayFirst(
                    "${plan.target.addr}:${plan.target.port}",
                    "${plan.endpoint.addr}:${plan.endpoint.port}",
                ),
            )
            val client = newClient(
                decision, pairingCode, plan.target, plan.endpoint, plan.dialTimeoutMs, udpOffer, relayTargets,
            )
            client.connect()
            finish(decision, pairingCode, plan.target, client, null)
        }
        is SessionPath.Plan.DirectFirst -> {
            val directTarget = "${plan.target.addr}:${plan.target.port}"
            val directClient = newClient(
                decision, pairingCode, plan.target, null, plan.dialTimeoutMs, udpOffer, relayTargets,
            )
            try {
                directClient.connect()
                finish(decision, pairingCode, plan.target, directClient, null)
            } catch (e: Exception) {
                val grant = plan.relayFallback
                if (grant == null || !SessionPath.isConnectivityFailure(e)) throw e
                Log.w(TAG, SessionPath.fallbackLine(directTarget, "${grant.addr}:${grant.port}", e))
                val relayClient = newClient(
                    decision, pairingCode, plan.target, grant, plan.dialTimeoutMs, udpOffer, relayTargets,
                )
                relayClient.connect()
                finish(
                    decision,
                    pairingCode,
                    plan.target,
                    relayClient,
                    null,
                    fallback = "$directTarget 不通（${e.javaClass.simpleName}）",
                )
            }
        }
    }

    private fun decide(
        configuredPins: List<String>,
        typedPin: String,
        allowPlaintext: Boolean,
        fromLookup: String?,
        pairingCode: String?,
    ): SessionTransport.Decision = SessionTransport.decide(
        configured = configuredPins,
        typed = typedPin,
        allowPlaintext = allowPlaintext,
        fromLookup = fromLookup,
        pairingCode = pairingCode,
    )

    /** 只造客户端、不连：竞速里每条腿各有一个实例，输的那条连同它的字段一起丢掉。 */
    private fun newClient(
        decision: SessionTransport.Decision,
        pairingCode: String?,
        candidate: Candidate,
        relay: RelayEndpoint?,
        connectTimeoutMs: Int,
        udpOffer: P2pChannel.Offer?,
        relayTargets: List<RelayTargets.Candidate>,
    ): SessionClient = when (decision.mode) {
        SessionTransport.Mode.Refused ->
            throw RefusedException(decision.error ?: "会话通道没有可信身份")
        SessionTransport.Mode.Deferred ->
            throw IOException("会话通道身份尚未判定：连接时缺少 lookup 结果")
        SessionTransport.Mode.PlaintextDev -> SessionClient(
            candidate.addr,
            candidate.port,
            relay = relay,
            connectTimeoutMs = connectTimeoutMs,
            udpOffer = udpOffer,
        )
        SessionTransport.Mode.TlsUnpinned -> SessionClient(
            candidate.addr,
            candidate.port,
            pairingCode = pairingCode,
            relay = relay,
            connectTimeoutMs = connectTimeoutMs,
            udpOffer = udpOffer,
            relayTargets = relayTargets,
        )
        SessionTransport.Mode.Tls -> SessionClient(
            candidate.addr,
            candidate.port,
            pinHex = decision.pins.first(),
            relay = relay,
            connectTimeoutMs = connectTimeoutMs,
            udpOffer = udpOffer,
            relayTargets = relayTargets,
        )
    }

    /** 在赢家那条原始流上完成 TLS + SRP，并组装 [Opened]。 */
    @Suppress("LongParameterList") // 与既有 finish 参数同组；redial 是 1.2 重试的新 TCP 来源，拆对象只会多一层转发。
    private fun finish(
        decision: SessionTransport.Decision,
        pairingCode: String?,
        candidate: Candidate,
        client: SessionClient,
        /** 已经建好但**还没跑会话 TLS**的原始流；null = 这个客户端自己 `connect()` 过了。 */
        raw: Socket? = null,
        fallback: String? = null,
        raced: String? = null,
        /** TLS 1.3 握手失败后换一条新原始流重试 1.2；null = 这条路不能重拨（中继/打洞）。 */
        redial: (() -> Socket)? = null,
    ): Opened {
        // 竞速只决定"哪条腿的传输先可用"，会话 TLS / pin / SRP 仍然只在赢家上跑一次。
        if (raw != null) client.establishOn(raw, redial)
        val route = SessionRoute.classify(
            viaRelay = client.viaRelay,
            candidateKind = candidate.kind,
            addr = candidate.addr,
            metaSent = client.routeMetaSent,
        )
        return try {
            Opened(
                client = client,
                label = labelFor(decision.mode, client, route),
                route = route,
                badge = decision.badge,
                srp = runSrp(client, pairingCode),
                fallback = fallback,
                raced = raced,
            )
        } catch (e: Exception) {
            try { client.close() } catch (_: Exception) { }
            throw e
        }
    }

    /** 有 pin 时逐条试：pin 不符换下一条（轮换期配置里可能还剩旧 pin），其余错误直接失败。 */
    private fun connectPinned(
        pins: List<String>,
        candidate: Candidate,
        relay: RelayEndpoint?,
        directConnectTimeoutMs: Int,
        udpOffer: P2pChannel.Offer?,
        relayTargets: List<RelayTargets.Candidate>,
    ): SessionClient {
        var lastPinError: Exception? = null
        for (pin in pins) {
            val client = SessionClient(
                candidate.addr,
                candidate.port,
                pinHex = pin,
                relay = relay,
                connectTimeoutMs = directConnectTimeoutMs,
                udpOffer = udpOffer,
                relayTargets = relayTargets,
            )
            try {
                client.connect()
                return client
            } catch (e: Exception) {
                try { client.close() } catch (_: Exception) { }
                if (!isPinMismatch(e)) throw e
                lastPinError = e
            }
        }
        throw lastPinError ?: IOException("会话通道 TLS 建链失败")
    }

    /**
     * 手上的码就跑 SRP-6a（2026-11-30 P0）。
     *
     * 以前只在自动化传了 srp_code 时才握手，于是**普通用户在界面上敲的码从来没进过 SRP**；
     * 而被控端 GUI 启动时永远带 `--require-code` —— 每次连都是 SRP_TIMEOUT。
     */
    private fun runSrp(client: SessionClient, pairingCode: String?): SessionClient.SrpResult? {
        val code = pairingCode?.trim()?.takeIf { it.isNotEmpty() }
        if (code == null) {
            // 没有码的会话（identity 由 pin 认）本来就不做 SRP：这是「无配对码 + 不要求
            // 配对的宿主」那条兼容路径，它不经过 srpHandshake，也就不存在降级问题。
            Log.w(TAG, "srp=skipped reason=no_pair_code")
            return null
        }
        return when (val result = client.srpHandshake(code)) {
            is SessionClient.SrpResult.Ok -> {
                Log.i(TAG, "srp_ok role=client")
                result
            }
            // 有码却不给 challenge（对端先发了业务帧）：srpHandshake 已经关链并给出
            // AUTH_FAILED + SRP_DOWNGRADE。这里只负责让它变成一次"连不上且原因可见"。
            is SessionClient.SrpResult.Failed -> throw IOException("SRP 握手失败：${result.reason}")
        }
    }

    /** 界面那一行：说清"加密到哪一档、凭什么算可信"（pin 校验 / 配对码 / 调试明文）。 */
    private fun labelFor(mode: SessionTransport.Mode, client: SessionClient, route: SessionRouteKind): String {
        if (mode == SessionTransport.Mode.PlaintextDev) {
            return SessionTransport.PLAINTEXT_LABEL
        }
        val identity = if (mode == SessionTransport.Mode.TlsUnpinned) "配对码认证" else "pin 已校验"
        return (if (client.viaRelay) "中继 · " else "") +
            "TLS ${client.negotiatedProtocol ?: "?"} · $identity · " + SessionRoute.label(route)
    }

}

/**
 * 在异常链里找 TLS_PIN_MISMATCH。
 *
 * 为什么是包级函数而不是 SessionChannel 的私有方法：会话建立失败的分类（"身份不符" vs
 * "网络抖动"）是产品判据，单测也要按同一条判据断言 —— 测试里另抄一份的结果是两边漂移后
 * 用例照样绿（CREW 的 NYCD-18：夹具与实现错在同一个假设上）。internal 只对同模块可见，
 * 不扩大对外 API。
 */
internal fun isPinMismatch(e: Throwable): Boolean {
    var current: Throwable? = e
    while (current != null) {
        if (current.message?.contains("TLS_PIN_MISMATCH") == true) return true
        current = current.cause
    }
    return false
}

/**
 * 「交接用光了本端预算」之后的最终失败（COL-259）。
 *
 * 它不是新的失败原因：最终那条腿确实没成（[message] 就是它的原文），但**这次失败的性质**是
 * 本端 5 秒活性预算到点 —— 界面按这个事实说「保持前台再试」，而不是把它当普通的连不上，
 * 更不是把它当 pin 问题。
 */
class ChannelDeadlineFailure(
    val expired: LegDeadline.Expired,
    finalFailure: Throwable,
) : IOException((finalFailure.message ?: expired.message).orEmpty(), expired) {
    init {
        // 原失败不在 cause 链上（cause 要让 Expired 占位，界面靠它拿 stage 与预算），但排查时不能丢。
        if (finalFailure !== expired) addSuppressed(finalFailure)
    }
}
