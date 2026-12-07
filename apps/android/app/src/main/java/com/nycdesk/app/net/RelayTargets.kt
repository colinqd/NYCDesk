package com.nycdesk.app.net

import java.net.ConnectException
import java.net.NoRouteToHostException
import java.net.SocketException
import java.net.SocketTimeoutException
import java.net.UnknownHostException

/**
 * 中继**拨哪里**：广告地址只是候选之一，不是唯一答案。
 *
 * 为什么必须有这一层（2026-12-07 现场）：服务端把中继地址广告成了它自己的全局 IPv6
 * （`[2408:8215:f1c:8980:c5:a89a:7593:afd6]:8443`），用户手机在 5G 上没有到那个地址的
 * 路由，于是客户端**只拨这一个**、拿到 `NoRouteToHostException` 就报 `RELAY_UNAVAILABLE`。
 * 而我们的架构里中继与信令共享同一个入口（`<信令主机>:<入口端口>`，首字节 `N` 即中继）——
 * 那条路是**这次会话刚刚验证过通的**（信令就是经它连上的），却被完全忽略。
 *
 * 判据：
 *   1. ① 广告地址（去掉未指定/链路本地这类一定不可达的字面量）；
 *   2. ② 信令主机 + 入口端口 —— 这一次会话的信令已经走通，它在同一秒里是可用的；
 *   3. 两个都失败才报 `RELAY_UNAVAILABLE`，并把**每个地址与失败类型**写进 reason：
 *      `tried=[2408:…]:8443(no_route),aisvr.asia:8443(timeout)`。
 *
 * 失败类型是**稳定词**而不是异常类名：`no_route`（没有到该地址的路由，秒失败）、
 * `timeout`（黑洞，等满预算）、`refused`（对端拒绝）、`dns`（主机名解析不出来）、
 * `not_relay`（连上了但对面不是中继：前导行读不懂/未鉴权就断开）。用户截图这行就知道
 * 该去改什么：`no_route` 是地址族不对，`timeout` 是端口没放行。
 */
object RelayTargets {

    /** 一个要拨的中继入口（地址 + 端口）。 */
    data class Candidate(val addr: String, val port: Int) {
        /** 日志/面板写法：IPv6 字面量必须带方括号，否则 `a:b:c:8443` 读不出端口。 */
        fun text(): String = hostText(addr) + ":" + port

        companion object {
            fun hostText(addr: String): String {
                val bare = addr.trim().removePrefix("[").removeSuffix("]")
                return if (bare.contains(':')) "[$bare]" else bare
            }
        }
    }

    /** 一次失败的拨号尝试。 */
    data class Attempt(val candidate: Candidate, val failure: String)

    const val FAIL_NO_ROUTE = "no_route"
    const val FAIL_TIMEOUT = "timeout"
    const val FAIL_REFUSED = "refused"
    const val FAIL_DNS = "dns"
    const val FAIL_NOT_RELAY = "not_relay"
    const val FAIL_OTHER = "other"

    /**
     * IPv6 字面量的建连预算上限。
     *
     * 没有路由时内核**立刻**返回 `ENETUNREACH`（不必等），但黑洞式的 v6（有默认路由、
     * 对端不响应）会一直等到 connect 超时。给它 3s 而不是会话那 10s：v6 这条路要么秒通、
     * 要么基本没戏，剩下的预算应该留给信令入口那条**已验证**的路。
     */
    const val IPV6_CONNECT_BUDGET_MS = 3_000

    /**
     * 本次会话的中继候选链（去重、保序）。
     *
     * @param entryPort 中继/信令共享入口的端口（生产 8443）。
     */
    fun chain(grant: RelayEndpoint, signalingHost: String, entryPort: Int): List<Candidate> {
        val ordered = LinkedHashMap<String, Candidate>()
        val add = { addr: String, port: Int ->
            val host = addr.trim().removePrefix("[").removeSuffix("]")
            if (host.isNotEmpty() && port in 1..65535 && !isUnusableLiteral(host)) {
                ordered.putIfAbsent(host.lowercase() + ":" + port, Candidate(host, port))
            }
        }
        add(grant.addr, grant.port)
        add(signalingHost, entryPort)
        return ordered.values.toList()
    }

    /** 失败类型（稳定词）。按**最内层**的异常判：`ConnectException` 里也可能裹着 timeout。 */
    fun classify(e: Throwable): String {
        var node: Throwable? = e
        while (node != null) {
            val text = node.message?.lowercase().orEmpty()
            when (node) {
                is NoRouteToHostException -> return FAIL_NO_ROUTE
                is SocketTimeoutException -> return FAIL_TIMEOUT
                is UnknownHostException -> return FAIL_DNS
                is ConnectException -> return if (text.contains("timed out")) FAIL_TIMEOUT else FAIL_REFUSED
                is SocketException -> when {
                    text.contains("unreachable") || text.contains("no route") -> return FAIL_NO_ROUTE
                    text.contains("refused") -> return FAIL_REFUSED
                    text.contains("timed out") -> return FAIL_TIMEOUT
                }
                else -> Unit
            }
            node = node.cause
        }
        return FAIL_OTHER
    }

    /**
     * 中继的这条拒绝算不算"这个地址不是中继"（可以换下一个地址再试）。
     *
     * 只有前导一个字节都没谈成的那两种算：`bad_prelude`（对面说的不是中继协议）、
     * `eof_before_paired`（连上就被关）。其余（bad_token / replay / superseded / role_taken /
     * session_mismatch / pair_timeout）都说明**票据已经在真中继上被消费或作废**——
     * 换地址重投同一张票只会再被拒一次，还可能触发 replay 防护。
     */
    fun isAddressMismatch(reason: String): Boolean =
        reason == "bad_prelude" || reason == "eof_before_paired"

    /** 一行 `tried=a(no_route),b(timeout)`；空表返回 `tried=`（不给假的"试过了"）。 */
    fun describe(attempts: List<Attempt>): String =
        "tried=" + attempts.joinToString(",") { it.candidate.text() + "(" + it.failure + ")" }

    /** 单条候选的建连预算：IPv6 字面量压到 [IPV6_CONNECT_BUDGET_MS]。 */
    fun connectBudgetMs(candidate: Candidate, timeoutMs: Int): Int {
        val v6 = candidate.addr.contains(':')
        return if (v6) minOf(timeoutMs, IPV6_CONNECT_BUDGET_MS) else timeoutMs
    }

    /**
     * 一定不可达的字面量：未指定地址与链路本地（`fe80::/10` 出不了本链路，拨它没有任何意义）。
     *
     * 刻意**不**排除回环：本机联调时中继就跑在 127.0.0.1 上，而且那是"已验证可达"的一条路。
     */
    private fun isUnusableLiteral(host: String): Boolean {
        val bare = host.lowercase()
        if (bare == "0.0.0.0" || bare == "::") return true
        return bare.startsWith("fe80:") || bare.startsWith("fe8") || bare.startsWith("fe9") ||
            bare.startsWith("fea") || bare.startsWith("feb")
    }
}
