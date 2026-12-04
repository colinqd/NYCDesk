package com.nycdesk.app.net

import com.nycdesk.app.protocol.Candidate
import java.net.Inet4Address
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
 * 判定只有两条依据，都取自本端：
 *   1. 候选是私有地址（RFC1918 / 链路本地 / 运营商级 NAT）→ 只有本机有一块网卡与它在**同一网段**
 *      时才可能连上；否则它属于另一个网络，拨出去只会超时；
 *   2. 候选是公网地址 → 照旧直连（这是端口映射那种部署形态）。
 *
 * 主机名不猜：老被控端可能报机器名，解析不了就没有网段可比，保持既有行为。
 * 纯 Kotlin，不碰 Android API，JVM 单测直接跑。
 */
object CandidateRouting {

    /** 本机一块网卡上的 IPv4 与前缀长度（`192.168.110.55` + 24）。 */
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
        val routable = allowed.firstOrNull { route(it.addr, local) == Route.Direct }
        if (routable != null) {
            val timeout = if (isPrivateOrNat(routable.addr)) LAN_DIAL_TIMEOUT_MS else WAN_DIAL_TIMEOUT_MS
            return Plan(routable, Route.Direct, timeout, "候选 ${routable.addr}:${routable.port} 可直连")
        }
        val first = allowed.first()
        return Plan(
            first,
            Route.Relay,
            LAN_DIAL_TIMEOUT_MS,
            "候选 ${first.addr}:${first.port} 是私有地址且本机不在同一网段，不能直连",
        )
    }

    /** 单条候选的判定（[plan] 与日志共用）。 */
    fun route(addr: String, local: List<Local>): Route {
        val candidateIp = parseIpv4(addr) ?: return Route.Direct
        if (!isPrivateOrNat(addr)) return Route.Direct
        val sameSubnet = local.any { loop ->
            val localIp = parseIpv4(loop.addr) ?: return@any false
            inSameSubnet(localIp, loop.prefix, candidateIp)
        }
        return if (sameSubnet) Route.Direct else Route.Relay
    }

    /**
     * 直连不可达时给用户的那句话（[plan] 判成 [Route.Relay] 且拿不到中继授权时用）。
     *
     * 两条出路必须同时写出来：用户能做的只有「连同一个网络」或「让被控端开中继」。
     * 抛底层异常原文（`failed to connect to /192.168.…`）等于把判定工作丢回给用户。
     */
    fun unreachableMessage(candidate: Candidate, local: List<Local>): String {
        val self = if (local.isEmpty()) {
            "本机没有可用的 IPv4 地址"
        } else {
            "你本机是 " + local.joinToString("、") { it.addr } + "，不在它的网段内"
        }
        return "被控端只公布了局域网地址 ${candidate.addr}:${candidate.port}（$self）：" +
            "要么连到同一个 WiFi（同一个局域网）后重连，要么让被控端启用中继再连。"
    }

    /** 本机当前的非回环 IPv4。取不到时返回空表：判成"不可直连"比猜一个网段安全。 */
    fun localV4(): List<Local> = try {
        NetworkInterface.getNetworkInterfaces()?.toList().orEmpty()
            .filter { runCatching { it.isUp && !it.isLoopback }.getOrDefault(false) }
            .flatMap { nic -> nic.interfaceAddresses }
            .mapNotNull { address ->
                val ip = address.address as? Inet4Address ?: return@mapNotNull null
                Local(ip.hostAddress.orEmpty(), address.networkPrefixLength.toInt())
            }
            .filter { parseIpv4(it.addr) != null }
    } catch (_: Exception) {
        emptyList()
    }

    private fun isWildcard(addr: String): Boolean =
        parseIpv4(addr)?.let { it == 0 } ?: false

    private fun isLoopback(addr: String): Boolean =
        parseIpv4(addr)?.let { (it ushr 24) == 127 } ?: false

    /** 私有 / 链路本地 / 运营商级 NAT：公网上都不可达，只能同网段直连或走中继。 */
    private fun isPrivateOrNat(addr: String): Boolean {
        if (SessionRoute.isPrivateAddress(addr)) return true
        val octets = addr.trim().split('.').map { it.toIntOrNull() ?: return false }
        // 100.64.0.0/10：运营商级 NAT（蜂窝网络下被控端自己也在这一段时才会报出来）。
        return octets.size == 4 && octets[0] == 100 && octets[1] in 64..127
    }

    private fun inSameSubnet(localIp: Int, prefix: Int, candidateIp: Int): Boolean {
        val bits = prefix.coerceIn(0, 32)
        val mask = if (bits == 0) 0 else (-1 shl (32 - bits))
        return (localIp and mask) == (candidateIp and mask)
    }

    /** 严格的点分十进制 IPv4；不合格返回 null（主机名、IPv6、带端口的串都不猜）。 */
    private fun parseIpv4(text: String): Int? {
        val trimmed = text.trim()
        if (trimmed.isEmpty() || trimmed.contains(':')) return null
        val parts = trimmed.split('.')
        if (parts.size != 4) return null
        var value = 0
        for (part in parts) {
            if (part.isEmpty() || part.length > 3) return null
            val octet = part.toIntOrNull() ?: return null
            if (octet !in 0..255) return null
            value = (value shl 8) or octet
        }
        return value
    }
}
