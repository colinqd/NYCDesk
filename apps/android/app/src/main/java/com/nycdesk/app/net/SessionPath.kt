package com.nycdesk.app.net

import com.nycdesk.app.protocol.Candidate
import java.net.ConnectException
import java.net.NoRouteToHostException
import java.net.SocketException
import java.net.SocketTimeoutException
import java.net.UnknownHostException
import javax.net.ssl.SSLHandshakeException

/**
 * 本次会话走哪条路：**可达性优先**，中继只在直连真的不通时才用。
 *
 * 为什么需要这一层（2026-12-05 现场，NYCD-157）：候选探测已经算出「同网段、可直连」
 * （`candidate plan=Direct addr=192.168.110.228:7812 local=192.168.110.217/24`），而选路那一段
 * 的判据是「服务器给了中继授权就走中继」——一个**已经成立的直连事实**被另一条腿的授权盖掉，
 * 于是同网段的两台机器绕去加利福尼亚：面板 `链路 TLSv1.3·中继`、`RTT 869 ms`，
 * 宿主 17:06:51 发的 120 KB 关键帧在途 8.4 秒（同网段本该毫秒级）。
 *
 * 判据顺序（每一支都用**已经观测到的事实**，不猜）：
 *   1. 候选表里没有被控端公布的可拨地址 → [Plan.Unreachable]（那是服务器侧的问题，报它自己的话）；
 *   2. [CandidateRouting] 判候选可直连 → [Plan.DirectFirst]，有授权就把票据留作**后备**；
 *      直连失败（超时/被拒/握手不成）才用后备，回落在日志与界面上都留痕；
 *   3. 候选不可直连（私有地址 + 不在同一网段）→ 只能中继。没授权就是明确失败，
 *      **不**回落一条一定不可达的地址（那会把"连不上"说成"超时"）；
 *   4. 走中继时授权本身必须可用：过期/缺字段在中继拨号之前就报出来，不静默换路。
 *
 * 什么错误算"直连失败"由 [isConnectivityFailure] 定义，而且是**白名单**：只有连接层的
 * 超时/拒绝/路由不通/握手不成才算。身份类错误（pin 不符、身份变更、SRP 失败、明文被拒）
 * 一律不回落 —— 换了路它们还会以同样的方式失败，而"用中继再试一次"会把
 * 「这台机器的身份变了」洗成「直连偶发不通」（NYCD-34/NYCD-40 的老病）。
 *
 * 纯 Kotlin，不碰 Android API，JVM 单测直接跑。
 */
object SessionPath {

    /** 计划要的第一步走哪种传输（日志与界面共用同一套叫法）。 */
    enum class Kind { Direct, Relay }

    sealed class Plan {
        abstract val candidate: Candidate?
        abstract val dialTimeoutMs: Int

        /** 日志/界面的一行事实（不含票据：票据绝不进日志）。 */
        abstract fun describe(): String

        /** 可直连的候选先用；[relayFallback] 非空 = 直连不通时允许回落中继。 */
        data class DirectFirst(
            val target: Candidate,
            val relayFallback: RelayEndpoint?,
            override val dialTimeoutMs: Int,
            /**
             * 直连是否**已被证实**（本机有一块网卡与候选同网段）。
             *
             * false = 这条直连是猜的（主机名/判不出来的字面量）：中继必须同时准备起来，
             * 界面也不许写「（直连）」—— 用户看到的每个字都要对应一个事实。
             */
            val directConfirmed: Boolean = true,
        ) : Plan() {
            override val candidate: Candidate get() = target

            override fun describe(): String =
                "path=direct addr=${target.addr}:${target.port} " +
                    "fallback=" + if (relayFallback == null) "none" else "relay" +
                    " confirmed=" + directConfirmed +
                    " reason=candidate-reachable"
        }

        /** 候选不可直连：这条会话只有中继一条腿。 */
        data class RelayFirst(
            val target: Candidate,
            val endpoint: RelayEndpoint,
            override val dialTimeoutMs: Int,
            val reason: String,
        ) : Plan() {
            override val candidate: Candidate get() = target

            override fun describe(): String =
                "path=relay reason=$reason addr=${target.addr}:${target.port} " +
                    "relay=${endpoint.addr}:${endpoint.port}"
        }

        /** 没有可走的路：候选表空了，或候选不可直连而服务器没给中继。 */
        data class Unreachable(
            override val candidate: Candidate?,
            val reason: String,
        ) : Plan() {
            override val dialTimeoutMs: Int get() = CandidateRouting.LAN_DIAL_TIMEOUT_MS

            override fun describe(): String = "path=none reason=$reason"
        }
    }

    /**
     * 排出本次会话的路径计划。
     *
     * @param grant 服务器给的中继授权（null = 这台服务器没配中继）。
     * @param nowMs 只用于判票据过期；注入是为了单测不必等真实时间。
     */
    fun plan(
        candidatePlan: CandidateRouting.Plan,
        grant: RelayEndpoint?,
        nowMs: Long,
    ): Plan {
        val candidate = candidatePlan.candidate
            ?: return Plan.Unreachable(null, candidatePlan.reason)
        // 「可直连」这个事实由探测层给出（`relayRequired` = 候选是私有地址且本机不在那个网段）。
        val direct = !candidatePlan.relayRequired
        if (grant == null) {
            return if (direct) {
                Plan.DirectFirst(
                    candidate,
                    null,
                    candidatePlan.dialTimeoutMs,
                    candidatePlan.directConfirmed,
                )
            } else {
                // 不可达 + 没有中继：调用方要把它翻成"连同一个网络，或让被控端开中继"。
                Plan.Unreachable(candidate, REASON_RELAY_REQUIRED_WITHOUT_GRANT)
            }
        }
        if (direct) {
            // 直连可用时票据只是后备：过期/缺字段的票据在**这里**就不该拦住会话，
            // 它影响的是"直连失败后还有没有第二跳"，不影响这一次能不能连上。
            val usable = grant.takeIf { !it.isExpired(nowMs) && it.isComplete }
            return Plan.DirectFirst(
                candidate,
                usable,
                candidatePlan.dialTimeoutMs,
                candidatePlan.directConfirmed,
            )
        }
        // 只有中继一条腿：票据不可用就是明确失败，不换成一条一定不可达的直连。
        RelayPolicy.decide(grant, nowMs)
        return Plan.RelayFirst(candidate, grant, candidatePlan.dialTimeoutMs, REASON_CANDIDATE_UNREACHABLE)
    }

    /** 不可达但候选本身合法：调用方据此给"连同一个网络 / 开中继"那句话。 */
    const val REASON_RELAY_REQUIRED_WITHOUT_GRANT = "relay-required-without-grant"
    /** 候选是被控端的私有地址且本机不在那个网段：直连不可能成立。 */
    const val REASON_CANDIDATE_UNREACHABLE = "candidate-unreachable"

    /**
     * 走不通时给用户的那句话。
     *
     * 候选合法时用 [CandidateRouting.unreachableMessage]（它写的两条出路是用户真能做的）；
     * 候选表为空时只有计划层自己知道原因（被控端没注册、配对码已用），原样交给用户。
     */
    fun unreachableMessage(plan: Plan.Unreachable, local: List<CandidateRouting.Local>): String =
        plan.candidate?.let { CandidateRouting.unreachableMessage(it, local) } ?: plan.reason

    /**
     * 这次失败算不算"这条路不通"（= 允许回落中继）。
     *
     * 先整条 cause 链扫一遍身份/策略类错误：JSSE 会把 `CertificateException` 包在
     * `SSLHandshakeException` 里，按"最外层是不是握手异常"判会把 pin 不符当成路径问题
     * ——那正是安全错误被洗成"换个路再试"的入口（NYCD-34）。
     */
    fun isConnectivityFailure(e: Throwable): Boolean {
        var node: Throwable? = e
        while (node != null) {
            if (isIdentityFailure(node)) return false
            node = node.cause
        }
        node = e
        while (node != null) {
            if (isTransportFailure(node)) return true
            node = node.cause
        }
        return false
    }

    /**
     * 回落的留痕：去哪、为什么、从哪条路回来。
     *
     * 只写异常类型与原文，不写票据（[RelayEndpoint.token] 是一次性凭据）。
     */
    fun fallbackLine(from: String, to: String, e: Throwable): String {
        val detail = e.message ?: ""
        val reason = e.javaClass.simpleName + if (detail.isBlank()) "" else ": $detail"
        return "path=direct→relay from=$from to=$to reason=$reason"
    }

    /**
     * 身份/证书类失败的标记（`TlsPin` 里抛出的就是这几种 `CertificateException`）。
     *
     * 为什么不能只按**类型**判：`TlsPin.pinOnlyTrustManager` 抛的是 **裸 `CertificateException`**
     * 带这行消息，JSSE 再把它包进 `SSLHandshakeException`——于是错 pin 在调用方看来长得和
     * "握不上手"一模一样（本用例实测：只按类型白名单判，错 pin 会被当成路径问题回落中继，
     * 把「这台被控端的身份变了」洗成「直连偶发不通」，正是 NYCD-34 的老病）。
     */
    private val SECURITY_MARKERS = listOf(
        "TLS_PIN_MISMATCH",
        "TLS_IDENTITY_CHANGED",
        "TLS_CHAIN_INCOMPLETE",
        "TLS_CERT_EXPIRED",
        "TLS_CERT_NOT_YET_VALID",
    )

    private fun isIdentityFailure(e: Throwable): Boolean = when (e) {
        is TlsIdentityChangedException, is TlsPinMismatchException, is RelayException -> true
        is SessionChannel.RefusedException -> true
        else -> SECURITY_MARKERS.any { marker -> e.message?.contains(marker) == true }
    }

    /**
     * 这次失败是不是「等不到回应」这一类（与「被明确拒绝」相对）。
     *
     * 为什么单列一条：本端预算到点（[LegDeadline.Expired]）是**本端**没等到，它只在与
     * 「另一条腿也是等不到」时才配得上超时口径。`ConnectException`（refused）、
     * `NoRouteToHostException`、`UnknownHostException`、`SocketException`（reset/closed）
     * 都是对方或路由给了明确答复 —— 把它们说成超时会让用户去干等，而真正该做的是查端口/进程。
     * 白名单，不是黑名单：新异常默认不算超时。
     */
    fun isTimeoutFailure(e: Throwable): Boolean {
        var node: Throwable? = e
        while (node != null) {
            when (node) {
                is SocketTimeoutException, is SSLHandshakeException, is LegDeadline.Expired -> return true
                is ConnectException, is NoRouteToHostException, is UnknownHostException,
                is SocketException -> return false
            }
            node = node.cause
        }
        return false
    }

    private fun isTransportFailure(e: Throwable): Boolean = when (e) {
        // `SSLHandshakeException` 的 cause 链里没有身份类错误 = 这条路没握上（中间设备、
        // 对端根本不是被控端）。换中继是合理的下一跳。
        is SocketTimeoutException, is ConnectException, is NoRouteToHostException,
        is UnknownHostException, is SSLHandshakeException -> true
        // 本端的硬预算到点（LegDeadline）就是「这一条腿没成」，不是身份失败（COL-259）：
        // 现场 5 秒打洞交接到点时整次连接被抛掉了，而旁边那条 TCP 直连一次都没拨过。
        is LegDeadline.Expired -> true
        // "Connection reset" 这类：TCP 层已经被对端/中间设备掐断。
        is SocketException -> true
        else -> false
    }
}
