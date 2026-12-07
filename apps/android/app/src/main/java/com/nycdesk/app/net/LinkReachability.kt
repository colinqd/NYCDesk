package com.nycdesk.app.net

/**
 * 一条候选地址**能不能直拨**：按「本机与它是否在同一条链路」判，而不是按「现在是不是蜂窝」。
 *
 * 为什么要单独一层（2026-12-07 现场，NYCD-167）：主控端在 5G 上、被控端在家里局域网，
 * 面板写着 `正在建立会话通道：192.168.110.228:7812（直连）…` 然后长时间没有画面。
 * 上一版的判据（[CandidateRouting]）对**认不出来的地址一律算可直连**：
 *   * 任何 IPv6 字面量（`parseIpv4` 返回 null）→ Direct。被控端公布一条 ULA/链路本地地址时，
 *     客户端会把一条跨网络的地址当成"直连"去拨，白等满 6 秒预算；
 *   * 本机网卡的掩码不可用（`prefixLength` 为 0）时 `mask = 0`，于是**任何**私有地址都
 *     "同一网段" → Direct。一个 /0 掩码等于声称整个互联网都在自己网段里。
 * 两处都是"判不出来就当能通"（fail-open），而可达性判定错一侧的代价是用户多等一个超时。
 *
 * 所以这里把结论做成三态，并且**判不出来不许冒充可直连**：
 *   * [Kind.SameLink]：候选是私有/链路本地地址，且本机有一块网卡与它在同一网段 —— 拨；
 *   * [Kind.CrossLinkPrivate]：候选是私有/链路本地地址，本机不在那个网段 —— **不拨**
 *     （拨出去只换来一次超时，而且会把"连不上"说成"超时"）；
 *   * [Kind.Public]：候选是公网地址 —— 拨（端口映射那种部署形态）；
 *   * [Kind.Unknown]：主机名、判不出来的字面量 —— 保持既有行为去拨，但**不声称已确认**，
 *     调用方必须把中继同时准备起来（见 `PathRace`）。
 *
 * 纯 Kotlin，不碰 Android API，JVM 单测直接跑。
 */
object LinkReachability {

    enum class Kind {
        SameLink,
        CrossLinkPrivate,
        Public,
        Unknown,
    }

    /** 一条候选的判定结果；[reason] 是稳定词 + 人读的一句，日志与面板共用。 */
    data class Verdict(val kind: Kind, val reason: String) {
        /** 直拨是否成立：只有"确认跨链路"才禁止。 */
        val directPlausible: Boolean get() = kind != Kind.CrossLinkPrivate

        /** 直拨是否**已被证实**（不是猜的）。界面据此决定能不能写「（直连）」。 */
        val confirmed: Boolean get() = kind == Kind.SameLink
    }

    const val REASON_SAME_LINK = "candidate-same-link"
    const val REASON_CROSS_LINK_PRIVATE = "candidate-cross-link-private"
    const val REASON_PUBLIC = "candidate-public"
    const val REASON_UNKNOWN = "candidate-unknown"

    /**
     * 判定一条候选。
     *
     * @param local 本机的链路信息（IPv4 与 IPv6 都可以放进来，[CandidateRouting.Local] 只是
     *   「地址 + 前缀长度」）。掩码不可用的那几条会被**忽略**：拿它们比网段等于把整个
     *   互联网算成自己的网段。
     */
    fun classify(addr: String, local: List<CandidateRouting.Local>): Verdict {
        val text = addr.trim()
        if (text.isEmpty()) return Verdict(Kind.Unknown, REASON_UNKNOWN)
        if (text.contains(':')) return classifyV6(text, local)
        val ip = parseIpv4(text) ?: return Verdict(Kind.Unknown, REASON_UNKNOWN)
        if (isLoopbackV4(ip)) {
            val same = local.any { parseIpv4(it.addr)?.let(::isLoopbackV4) == true }
            return if (same) Verdict(Kind.SameLink, REASON_SAME_LINK)
            else Verdict(Kind.CrossLinkPrivate, REASON_CROSS_LINK_PRIVATE)
        }
        if (!isPrivateV4(ip)) return Verdict(Kind.Public, REASON_PUBLIC)
        val same = local.any { loop ->
            val localIp = parseIpv4(loop.addr) ?: return@any false
            usablePrefix(loop.prefix) && inSameSubnet(localIp, loop.prefix, ip)
        }
        return if (same) Verdict(Kind.SameLink, REASON_SAME_LINK)
        else Verdict(Kind.CrossLinkPrivate, REASON_CROSS_LINK_PRIVATE)
    }

    /** 本机这些链路信息里，有没有一条能证明"候选与我在同一网段"。 */
    fun sameLink(addr: String, local: List<CandidateRouting.Local>): Boolean =
        classify(addr, local).kind == Kind.SameLink

    private fun classifyV6(text: String, local: List<CandidateRouting.Local>): Verdict {
        val ip = parseIpv6(text) ?: return Verdict(Kind.Unknown, REASON_UNKNOWN)
        if (isLoopbackV6(ip)) {
            val same = local.any { loop -> parseIpv6(loop.addr)?.let(::isLoopbackV6) == true }
            return if (same) Verdict(Kind.SameLink, REASON_SAME_LINK)
            else Verdict(Kind.CrossLinkPrivate, REASON_CROSS_LINK_PRIVATE)
        }
        if (isGlobalV6(ip)) return Verdict(Kind.Public, REASON_PUBLIC)
        // 链路本地地址**没有 zone** 时判不出是哪条链路：`fe80::/64` 对每一台机器都是同一个
        // 前缀，拿它比 /64 会把"任何一台机器的链路本地地址"都判成同链路 —— 那正是这一层要
        // 修的 fail-open。被控端报的地址里没有 zone，所以这类候选一律按"确认跨链路"处理。
        if (isLinkLocalV6(ip)) return Verdict(Kind.CrossLinkPrivate, REASON_CROSS_LINK_PRIVATE)
        if (!isUniqueLocalV6(ip)) return Verdict(Kind.Unknown, REASON_UNKNOWN)
        // ULA（fc00::/7）只在同一条链路上有意义：同一个 /64 才算同一条链路。
        val same = local.any { loop ->
            val localIp = parseIpv6(loop.addr) ?: return@any false
            usablePrefix(loop.prefix) && samePrefix(ip, localIp, minOf(loop.prefix, 64))
        }
        return if (same) Verdict(Kind.SameLink, REASON_SAME_LINK)
        else Verdict(Kind.CrossLinkPrivate, REASON_CROSS_LINK_PRIVATE)
    }

    /** 前缀 0 不是"信息"，是"没有信息"：拿它比网段会让一切地址都匹配。 */
    private fun usablePrefix(prefix: Int): Boolean = prefix in 1..128

    private fun isLoopbackV4(ip: Int): Boolean = (ip ushr 24) == 127

    /** RFC1918 + 链路本地 + 运营商级 NAT：公网上都不可达。 */
    private fun isPrivateV4(ip: Int): Boolean {
        val a = (ip ushr 24) and 0xFF
        val b = (ip ushr 16) and 0xFF
        return when {
            a == 10 -> true
            a == 127 -> true
            a == 169 && b == 254 -> true
            a == 172 && b in 16..31 -> true
            a == 192 && b == 168 -> true
            a == 100 && b in 64..127 -> true
            else -> false
        }
    }

    private fun inSameSubnet(localIp: Int, prefix: Int, candidateIp: Int): Boolean {
        val bits = prefix.coerceIn(0, 32)
        if (bits == 0) return false
        val mask = -1 shl (32 - bits)
        return (localIp and mask) == (candidateIp and mask)
    }

    /** `::1` 才是回环；`::` 是"未指定"，由 [CandidateRouting] 当通配地址滤掉。 */
    private fun isLoopbackV6(ip: ByteArray): Boolean =
        ip.dropLast(1).all { it == 0.toByte() } && ip.last() == 1.toByte()

    fun isUnspecifiedV6(text: String): Boolean =
        parseIpv6(text)?.all { it == 0.toByte() } == true

    private fun isGlobalV6(ip: ByteArray): Boolean = (ip[0].toInt() and 0xE0) == 0x20

    /** fc00::/7（ULA）。 */
    private fun isUniqueLocalV6(ip: ByteArray): Boolean = (ip[0].toInt() and 0xFE) == 0xFC

    /** fe80::/10（链路本地）。 */
    private fun isLinkLocalV6(ip: ByteArray): Boolean =
        ip[0] == 0xFE.toByte() && (ip[1].toInt() and 0xC0) == 0x80

    private fun samePrefix(a: ByteArray, b: ByteArray, prefixBits: Int): Boolean {
        if (prefixBits <= 0) return false
        var remaining = prefixBits
        for (i in a.indices) {
            if (remaining <= 0) break
            val take = minOf(remaining, 8)
            val mask = (0xFF shl (8 - take)) and 0xFF
            if ((a[i].toInt() and mask) != (b[i].toInt() and mask)) return false
            remaining -= take
        }
        return true
    }

    /** 严格的点分十进制 IPv4；不合格返回 null（主机名、IPv6、带端口的串都不猜）。 */
    fun parseIpv4(text: String): Int? {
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

    /**
     * IPv6 字面量 → 16 字节。
     *
     * 只接受标准写法（含 `::` 压缩与 `%zone`）；`::ffff:192.168.1.1` 这类内嵌 IPv4 不猜，
     * 返回 null 让它落进 [Kind.Unknown]（照旧去拨，同时准备中继）——判错一侧的代价比认不出来大。
     */
    fun parseIpv6(text: String): ByteArray? {
        val bare = text.trim().substringBefore('%')
        if (bare.isEmpty() || !bare.contains(':')) return null
        val halves = bare.split("::")
        if (halves.size > 2) return null
        val head = if (halves[0].isEmpty()) emptyList() else halves[0].split(':')
        val tail = if (halves.size == 2) {
            if (halves[1].isEmpty()) emptyList() else halves[1].split(':')
        } else {
            emptyList()
        }
        if (head.any { it.isEmpty() } || tail.any { it.isEmpty() }) return null
        val groups = if (halves.size == 1) {
            if (head.size != 8) return null
            head
        } else {
            if (head.size + tail.size > 7) return null
            head + List(8 - head.size - tail.size) { "0" } + tail
        }
        val out = ByteArray(16)
        groups.forEachIndexed { index, group ->
            if (group.length > 4) return null
            val value = group.toIntOrNull(16) ?: return null
            out[index * 2] = ((value ushr 8) and 0xFF).toByte()
            out[index * 2 + 1] = (value and 0xFF).toByte()
        }
        return out
    }
}
