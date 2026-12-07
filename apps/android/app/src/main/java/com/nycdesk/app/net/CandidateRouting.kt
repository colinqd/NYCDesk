package com.nycdesk.app.net

import com.nycdesk.app.protocol.Candidate
import java.net.Inet4Address
import java.net.Inet6Address
import java.net.NetworkInterface

/**
 * lookup 下发的候选里，哪一条值得**真的去拨**。
 *
 * 为什么要这一层：被控端登记的是**它自己看到的地址**。主控端在家里时那是 `192.168.110.228`，
 * 主控端在蜂窝网络上时那个地址照样被原样拨出去 —— 然后等 6 秒、抛一句
 * `failed to connect to /192.168.110.228 (port 7812) from /10.69.150.157 ... after 6000ms`。
 * 现场（2026-12-04，NYCD-144）用户换了一台手机、走移动网络，看到的就是这句话，
 * 而"换手机"其实是"换了网络"。可达性在拨号**之前**就能判定，不需要等超时。
 *
 * 判定本身在 [LinkReachability]（三态，IPv4/IPv6 同一套判据）。这里只做"从候选表里挑一条"：
 *   * 有一条**确认同链路**的私有候选 → 优先它（局域网直连比绕服务器好）；
 *   * 没有，但有公网候选 → 拨公网候选（端口映射那种部署形态）；
 *   * 全都确认跨链路 → [Route.Relay]，**一条都不拨**（拨出去只换来一次超时）；
 *   * 判不出来的（主机名）→ 保持既有行为去拨，但 [Plan.directConfirmed] = false：
 *     调用方必须把中继同时准备起来，界面也不许写「（直连）」。
 *
 * 纯 Kotlin，不碰 Android API，JVM 单测直接跑。
 */
object CandidateRouting {

    /** 本机一块网卡上的地址与前缀长度（`192.168.110.55` + 24，IPv6 则是 `/64`）。 */
    data class Local(val addr: String, val prefix: Int)

    enum class Route {
        /** 本机与候选在同一网段（或候选是公网地址）：拨。 */
        Direct,

        /** 候选是被控端的私有地址，而本机不在那个网段：**不拨**，只能走中继。 */
        Relay,
    }

    /** 本次连接的计划：用哪条候选、能不能直连、直连允许等多久。 */
    data class Plan(
        val candidate: Candidate?,
        val route: Route,
        val dialTimeoutMs: Int,
        val reason: String,
        /** 直连是否**已被证实**（同链路）。false = 猜的（公网/主机名），中继要并行准备。 */
        val directConfirmed: Boolean = route == Route.Direct,
        /** 判定结论本身（日志与界面共用同一份，不各自再猜一遍）。 */
        val link: LinkReachability.Verdict = LinkReachability.Verdict(LinkReachability.Kind.Unknown, reason),
    ) {
        /** 有没有候选可用（false = 候选表里没有一条能用的，连中继都无从谈起）。 */
        val usable: Boolean get() = candidate != null

        /** 只能走中继：直连一定不可达，拨出去只会换来一次超时。 */
        val relayRequired: Boolean get() = candidate != null && route == Route.Relay
    }

    /** 局域网直连的 TCP 预算：同网段 RTT 是个位数毫秒，2 秒不答就是不在了。 */
    const val LAN_DIAL_TIMEOUT_MS = 2_000

    /** 公网直连的 TCP 预算（与 [SessionClient] 的既有默认一致）。 */
    const val WAN_DIAL_TIMEOUT_MS = 6_000

    /**
     * 排出本次连接的计划。
     *
     * 优先可直连的那条：[relay] 不该被一条本来就拨不通的候选挡在后面 —— 服务器给中继授权是
     * 另一条腿，但候选列表里真有一条能拨通的地址时，直连比绕服务器更好。
     *
     * @param local 本机的链路信息，IPv4 与 IPv6 都放进来（[localLinks]）。
     */
    fun plan(candidates: List<Candidate>, local: List<Local>): Plan {
        val allowed = candidates.filter { it.addr.isNotBlank() && it.port in 1..65535 }
            .filterNot { isWildcard(it.addr) }
            // 回环候选是被控端自己的 127.0.0.1：本机不在回环上时拨它等于拨自己。
            .filter { !isLoopback(it.addr) || local.any { loop -> isLoopback(loop.addr) } }
        if (allowed.isEmpty()) {
            return Plan(
                null,
                Route.Direct,
                WAN_DIAL_TIMEOUT_MS,
                "lookup 没有给出可用候选（被控端未注册、配对码已用，或候选全是回环/通配地址）",
            )
        }
        // 已证实的同链路优先，其次才是"判不出来"与公网 —— 后者拨出去可能成立，但不是事实。
        val judged = allowed.map { it to LinkReachability.classify(it.addr, local) }
        val routable = judged.firstOrNull { it.second.kind == LinkReachability.Kind.SameLink }
            ?: judged.firstOrNull { it.second.directPlausible }
        if (routable != null) {
            val (candidate, verdict) = routable
            val timeout = if (verdict.kind == LinkReachability.Kind.SameLink) {
                LAN_DIAL_TIMEOUT_MS
            } else {
                WAN_DIAL_TIMEOUT_MS
            }
            return Plan(
                candidate,
                Route.Direct,
                timeout,
                "候选 ${candidate.addr}:${candidate.port} ${verdict.reason}",
                directConfirmed = verdict.confirmed,
                link = verdict,
            )
        }
        val first = allowed.first()
        val verdict = judged.first().second
        return Plan(
            first,
            Route.Relay,
            LAN_DIAL_TIMEOUT_MS,
            "候选 ${first.addr}:${first.port} 是私有地址且本机不在同一网段，不能直连",
            directConfirmed = false,
            link = verdict,
        )
    }

    /** 单条候选的判定（[plan] 与日志共用）。 */
    fun route(addr: String, local: List<Local>): Route =
        if (LinkReachability.classify(addr, local).directPlausible) Route.Direct else Route.Relay

    /**
     * 直连不可达时给用户的那句话（[plan] 判成 [Route.Relay] 且拿不到中继授权时用）。
     *
     * 两条出路必须同时写出来：用户能做的只有「连同一个网络」或「让被控端开中继」。
     * 抛底层异常原文（`failed to connect to /192.168.…`）等于把判定工作丢回给用户。
     */
    fun unreachableMessage(candidate: Candidate, local: List<Local>): String {
        val self = if (local.isEmpty()) {
            "本机没有可用的 IP 地址"
        } else {
            "你本机是 " + local.joinToString("、") { it.addr } + "，不在它的网段内"
        }
        return "被控端只公布了局域网地址 ${candidate.addr}:${candidate.port}（$self）：" +
            "要么连到同一个 WiFi（同一个局域网）后重连，要么让被控端启用中继再连。"
    }

    /** 本机当前的非回环 IPv4。取不到时返回空表：判成"不可直连"比猜一个网段安全。 */
    fun localV4(): List<Local> = localLinks(ipv6 = false)

    /** 本机当前的非回环 IPv6（判 ULA/链路本地候选是否同链路要用）。 */
    fun localV6(): List<Local> = localLinks(ipv6 = true)

    /** IPv4 + IPv6：可达性判定的完整输入。 */
    fun localLinks(): List<Local> = localV4() + localV6()

    private fun localLinks(ipv6: Boolean): List<Local> = try {
        NetworkInterface.getNetworkInterfaces()?.toList().orEmpty()
            .filter { runCatching { it.isUp && !it.isLoopback }.getOrDefault(false) }
            .flatMap { nic -> nic.interfaceAddresses }
            .mapNotNull { address ->
                val ip = if (ipv6) {
                    address.address as? Inet6Address ?: return@mapNotNull null
                } else {
                    address.address as? Inet4Address ?: return@mapNotNull null
                }
                // IPv6 的 scope id 不是地址的一部分（`fe80::1%wlan0` 只在本机有意义）。
                Local(ip.hostAddress.orEmpty().substringBefore('%'), address.networkPrefixLength.toInt())
            }
            .filter { it.addr.isNotBlank() }
    } catch (_: Exception) {
        emptyList()
    }

    private fun isWildcard(addr: String): Boolean {
        LinkReachability.parseIpv4(addr)?.let { return it == 0 }
        return LinkReachability.isUnspecifiedV6(addr)
    }

    private fun isLoopback(addr: String): Boolean {
        LinkReachability.parseIpv4(addr)?.let { return (it ushr 24) == 127 }
        return LinkReachability.parseIpv6(addr)?.let { bytes ->
            bytes.dropLast(1).all { it == 0.toByte() } && bytes.last() == 1.toByte()
        } ?: false
    }
}
