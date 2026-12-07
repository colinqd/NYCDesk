package com.nycdesk.app.net

import android.util.Log
import com.nycdesk.app.protocol.Candidate
import java.io.IOException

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
    )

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
        val decision = SessionTransport.decide(
            configured = configuredPins,
            typed = typedPin,
            allowPlaintext = allowPlaintext,
            fromLookup = fromLookup,
            pairingCode = pairingCode,
        )
        val client = when (decision.mode) {
            SessionTransport.Mode.Refused ->
                throw RefusedException(decision.error ?: "会话通道没有可信身份")
            // 连接时 lookup 已经回来：这里再出现 Deferred 说明调用方没把 lookup 的结果带进来，
            // 那是接线错误，不是「身份还没到」。
            SessionTransport.Mode.Deferred ->
                throw IOException("会话通道身份尚未判定：连接时缺少 lookup 结果")
            SessionTransport.Mode.PlaintextDev -> {
                Log.w(TAG, "会话通道明文：调试开关显式打开（仅联调），界面会常驻未加密标识")
                SessionClient(
                    candidate.addr,
                    candidate.port,
                    relay = relay,
                    connectTimeoutMs = directConnectTimeoutMs,
                    udpOffer = udpOffer,
                ).also { it.connect() }
            }
            // 空 pin + 有码：TLS 不钉身份，身份交给 SRP。码在这里交给客户端——这条参数
            // 就是"产品路径到底会不会用配对码认证"的唯一事实来源。
            SessionTransport.Mode.TlsUnpinned ->
                SessionClient(
                    candidate.addr,
                    candidate.port,
                    pairingCode = pairingCode,
                    relay = relay,
                    connectTimeoutMs = directConnectTimeoutMs,
                    udpOffer = udpOffer,
                    relayTargets = relayTargets,
                ).also { it.connect() }
            SessionTransport.Mode.Tls ->
                connectPinned(decision.pins, candidate, relay, directConnectTimeoutMs, udpOffer, relayTargets)
        }
        // 路由的判据在 SessionRoute：这里只把**本端确实知道的三件事**交过去 ——
        // 是否走了中继前导、候选是不是被控端自己的本机地址、本端有没有真的设 ALPN/SNI。
        // 不再用「协商回来的 ALPN 为空」判"未分流"：muxd 只窥探 ClientHello 后原样
        // 转发，被控端从不回选，那条判据在这套架构里恒为「未分流」，是纯粹的误报。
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
            )
        } catch (e: Exception) {
            try { client.close() } catch (_: Exception) { }
            throw e
        }
    }

    /**
     * 按 [SessionPath.Plan] 建链：可直连的候选**先用**，直连真的不通才用中继后备。
     *
     * 为什么直连失败要在**这里**重来一次整条建链（而不是在 [SessionClient] 里换 socket）：
     * 中继是另一条 TCP（先跑票据前导，再在同一流上做会话 TLS），换路等于换一条连接；
     * 而"先直连还是先中继"这个判断属于计划层，不属于传输层。
     *
     * 回落的三个约束：
     *   1. 只有 [SessionPath.isConnectivityFailure] 白名单里的失败才回落（身份类错误不换路再试：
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
    ): Opened = when (plan) {
        is SessionPath.Plan.Unreachable -> throw IOException(plan.reason)
        is SessionPath.Plan.RelayFirst -> open(
            candidate = plan.target,
            configuredPins = configuredPins,
            typedPin = typedPin,
            fromLookup = fromLookup,
            pairingCode = pairingCode,
            allowPlaintext = allowPlaintext,
            relay = plan.endpoint,
            directConnectTimeoutMs = plan.dialTimeoutMs,
            udpOffer = udpOffer,
            relayTargets = relayTargets,
        )
        is SessionPath.Plan.DirectFirst -> {
            val candidate = plan.target
            val directTarget = "${candidate.addr}:${candidate.port}"
            try {
                open(
                    candidate = candidate,
                    configuredPins = configuredPins,
                    typedPin = typedPin,
                    fromLookup = fromLookup,
                    pairingCode = pairingCode,
                    allowPlaintext = allowPlaintext,
                    relay = null,
                    directConnectTimeoutMs = plan.dialTimeoutMs,
                    udpOffer = udpOffer,
                )
            } catch (e: Exception) {
                val grant = plan.relayFallback
                if (grant == null || !SessionPath.isConnectivityFailure(e)) throw e
                Log.w(TAG, SessionPath.fallbackLine(directTarget, "${grant.addr}:${grant.port}", e))
                val relayed = open(
                    candidate = candidate,
                    configuredPins = configuredPins,
                    typedPin = typedPin,
                    fromLookup = fromLookup,
                    pairingCode = pairingCode,
                    allowPlaintext = allowPlaintext,
                    relay = grant,
                    directConnectTimeoutMs = plan.dialTimeoutMs,
                    udpOffer = udpOffer,
                    relayTargets = relayTargets,
                )
                Opened(
                    client = relayed.client,
                    label = relayed.label,
                    route = relayed.route,
                    badge = relayed.badge,
                    srp = relayed.srp,
                    fallback = "$directTarget 不通（${e.javaClass.simpleName}）",
                )
            }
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
            Log.w(TAG, "srp=skipped reason=no_pair_code")
            return null
        }
        return when (val result = client.srpHandshake(code)) {
            is SessionClient.SrpResult.Ok -> {
                Log.i(TAG, "srp_ok role=client")
                result
            }
            // 对端没要求配对码：必须在日志里明写，别让"这次没做认证"变得看不出来。
            is SessionClient.SrpResult.NotRequired -> {
                Log.w(TAG, "srp=not_required reason=host_sent_traffic_before_challenge")
                result
            }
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
