package com.nycdesk.server.core

/**
 * 本机地址的分类与排序。
 *
 * 为什么这件事值得一个纯函数：手机上「服务器该报哪个地址」是这类工具最容易骗人的地方。
 * 蜂窝网络下 `NetworkInterface` 常常给一个 `10.x` 或 `100.64.x` 的**运营商内网**地址，
 * 界面照抄上去，用户会拿去填客户端，然后永远超时；Wi-Fi 下又可能同时有 IPv4 与公网 IPv6。
 * 这里把「能用/不能用/该优先用哪个」判清楚，界面只负责显示与允许覆盖。
 *
 * 纯函数、不碰 android.*：单测可以直接喂一组地址逐条断言（真机上跑出来的地址就那几种）。
 */
object NetworkAddresses {

    enum class Kind(val label: String) {
        LOOPBACK("回环"),
        LINK_LOCAL("链路本地"),
        IPV4_CGNAT("运营商 NAT"),
        IPV4_PRIVATE("局域网 IPv4"),
        IPV4_PUBLIC("公网 IPv4"),
        IPV6_ULA("内网 IPv6"),
        IPV6_GLOBAL("公网 IPv6"),
        OTHER("其他"),
    }

    /**
     * 能不能作为「别人来连我」的地址。
     *
     * 回环与链路本地（fe80::/10、169.254/16）在别的机器上没有意义；100.64/10 是运营商级 NAT，
     * 同一运营商内都未必通，外网更不可能主动连进来。
     */
    fun isAdvertisable(kind: Kind): Boolean = when (kind) {
        Kind.IPV6_GLOBAL, Kind.IPV4_PRIVATE, Kind.IPV4_PUBLIC, Kind.IPV6_ULA -> true
        Kind.LOOPBACK, Kind.LINK_LOCAL, Kind.IPV4_CGNAT, Kind.OTHER -> false
    }

    fun classify(host: String): Kind {
        val address = host.trim().removeSurrounding("[", "]")
        if (address.contains(':')) {
            return classifyIpv6(address.lowercase())
        }
        val octets = address.split('.').mapNotNull { it.toIntOrNull() }
        if (octets.size != 4 || octets.any { it !in 0..255 }) {
            return Kind.OTHER
        }
        val (a, b) = octets
        return when {
            a == 127 -> Kind.LOOPBACK
            a == 169 && b == 254 -> Kind.LINK_LOCAL
            a == 100 && b in 64..127 -> Kind.IPV4_CGNAT
            a == 10 -> Kind.IPV4_PRIVATE
            a == 192 && b == 168 -> Kind.IPV4_PRIVATE
            a == 172 && b in 16..31 -> Kind.IPV4_PRIVATE
            else -> Kind.IPV4_PUBLIC
        }
    }

    private fun classifyIpv6(address: String): Kind {
        if (address == "::1" || address == "0:0:0:0:0:0:0:1") {
            return Kind.LOOPBACK
        }
        val firstGroup = address.substringBefore(':').ifEmpty { "0" }
        val first = firstGroup.toIntOrNull(16) ?: return Kind.OTHER
        return when {
            first and 0xffc0 == 0xfe80 -> Kind.LINK_LOCAL
            first and 0xfe00 == 0xfc00 -> Kind.IPV6_ULA
            first and 0xe000 == 0x2000 -> Kind.IPV6_GLOBAL
            else -> Kind.OTHER
        }
    }

    /**
     * 排序：越靠前越该被当成「对外地址」。
     *
     * 公网 IPv6 排第一，因为它是蜂窝/异地唯一可能被主动连进来的形态；
     * 局域网 IPv4 排第二，因为同网段场景最常见、也最省事；运营商 NAT 排最后（不可用，仅展示）。
     */
    fun rank(hosts: List<String>): List<String> = hosts
        .map { it.trim() }
        .filter { it.isNotEmpty() }
        .distinct()
        .sortedWith(compareBy({ priority(classify(it)) }, { it }))

    private fun priority(kind: Kind): Int = when (kind) {
        Kind.IPV6_GLOBAL -> 0
        Kind.IPV4_PRIVATE -> 1
        Kind.IPV4_PUBLIC -> 2
        Kind.IPV6_ULA -> 3
        Kind.LINK_LOCAL -> 4
        Kind.IPV4_CGNAT -> 5
        Kind.LOOPBACK -> 6
        Kind.OTHER -> 7
    }

    /**
     * 可以直接填进客户端的 `host:port`。IPv6 必须加方括号，否则 `::1:8443` 会被当成地址的一部分。
     * 这个串就是「点一下复制」复制出去的东西，和界面上显示的文字保持同源。
     */
    fun endpoint(host: String, port: Int): String =
        if (host.contains(':')) "[$host]:$port" else "$host:$port"

    /** 界面显示用：`192.168.1.5:8443（局域网 IPv4）`。 */
    fun display(host: String, port: Int): String =
        "${endpoint(host, port)}（${classify(host).label}）"

    /** 下发给会话两端的中继地址用哪个 host：取排序后第一个「可对外」的。 */
    fun preferred(hosts: List<String>): String? =
        rank(hosts).firstOrNull { isAdvertisable(classify(it)) }

    /**
     * 用户最该看到的一句提醒。返回 null 表示有可对外地址。
     *
     * 蜂窝网络下 CGNAT 是**默认情况**而不是异常，所以这句话要具体到「怎么办」，
     * 不能只说「不可用」。
     */
    fun reachabilityWarning(hosts: List<String>): String? {
        if (preferred(hosts) != null) {
            return null
        }
        val cellular = hosts.any { classify(it) == Kind.IPV4_CGNAT }
        return if (cellular) {
            "当前是运营商 NAT 地址（100.64.0.0/10），外网无法主动连进来；" +
                "只有在同一个局域网内、或运营商分配了公网 IPv6 时才能被远程连到。"
        } else {
            "没有找到可对外的地址（只有回环/链路本地）：把手机连上 Wi-Fi 或等网络就绪后再启动。"
        }
    }
}
