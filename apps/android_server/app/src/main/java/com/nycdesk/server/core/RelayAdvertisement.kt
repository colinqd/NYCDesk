package com.nycdesk.server.core

/**
 * 「中继广告地址」——信令下发给会话两端、让它们去拨的那个地址。
 *
 * 2026-12-07 现场事故（用户真机）：广告地址是**手机自己的全局 IPv6**
 * `2408:8215:f1c:8980:…:8443`，客户端从 5G 拨它直接 `NoRouteToHostException`。
 * 根因是我上一轮的默认口径错了：那时按 `NetworkAddresses.preferred()` 挑「最像对外的
 * 本机地址」，而它会把公网 IPv6 排第一 —— 本机地址**不是**别人能拨到的地址。
 *
 * 现在的规则：
 *   - 只认**用户配置的对外入口**（域名或公网 IPv4，可带端口）；
 *   - 没配 = **中继关闭**，而不是回落到某个本机地址（回落产生的错误是「连不上」，
 *     而真实原因是「没人告诉你该拨哪儿」）；
 *   - 用户显式填了本机地址/内网地址时不拒绝（他自己可能清楚），但必须**警告**。
 */
object RelayAdvertisement {

    private val LOCAL_KINDS = setOf(
        NetworkAddresses.Kind.LOOPBACK,
        NetworkAddresses.Kind.LINK_LOCAL,
        NetworkAddresses.Kind.IPV4_CGNAT,
        NetworkAddresses.Kind.IPV4_PRIVATE,
        NetworkAddresses.Kind.IPV6_ULA,
    )

    sealed class Decision {
        data class Advertise(val host: String, val port: Int, val warnings: List<String>) : Decision()
        data class Disabled(val reason: String) : Decision()
    }

    /**
     * @param configured 用户填的对外入口（可带 `host:port`、可带 `https://` 前缀与尾斜杠）
     * @param deviceAddresses 本机当前所有地址（用来识别「你填的是本机地址」）
     * @param entryPort 入口端口（配置里没写端口时用它）
     */
    fun resolve(configured: String, deviceAddresses: List<String>, entryPort: Int): Decision {
        val endpoint = parseEndpoint(configured, entryPort)
            ?: return Decision.Disabled(
                "未配置对外入口（域名或公网 IPv4，例如 aisvr.asia:8443）。中继因此关闭：" +
                    "第一次连接仍可用（直连/打洞），但切换网络后无法恢复。" +
                    "本机地址不能当广告地址——别人拨不到它。",
            )
        val (host, port) = endpoint
        val warnings = mutableListOf<String>()
        val kind = NetworkAddresses.classify(host)
        if (host in deviceAddresses) {
            warnings += "填的是本机地址（$host）：如果它不是路由器的公网地址，" +
                "外面的客户端会 NoRouteToHost"
        }
        // 域名与公网地址（含 Kind.OTHER：解析不了就当域名）不警告；只有「一看就知道是内网」的才警告。
        if (kind in LOCAL_KINDS) {
            warnings += "$host 是${kind.label}地址：只有同局域网/同运营商的机器可能拨得通"
        }
        return Decision.Advertise(host, port, warnings)
    }

    /**
     * 解析 `host` / `host:port` / `[v6]:port` / `https://host:port/path` 这几种写法。
     * 返回 null 表示空输入（= 没配置）。
     */
    fun parseEndpoint(raw: String, defaultPort: Int): Pair<String, Int>? {
        var text = raw.trim()
        if (text.isEmpty()) {
            return null
        }
        text = text.removePrefix("https://").removePrefix("http://")
        text = text.substringBefore('/').substringBefore('?')
        if (text.isEmpty()) {
            return null
        }
        if (text.startsWith("[")) {
            val close = text.indexOf(']')
            if (close <= 1) {
                return null
            }
            val host = text.substring(1, close)
            val rest = text.substring(close + 1).removePrefix(":")
            val port = rest.toIntOrNull() ?: defaultPort
            return host to port.coerceIn(1, 65535)
        }
        // 裸 IPv6（没有方括号、冒号多于一个）→ 没有端口
        if (text.count { it == ':' } > 1) {
            return text to defaultPort
        }
        val host = text.substringBefore(':')
        if (host.isEmpty()) {
            return null
        }
        val port = text.substringAfter(':', "").toIntOrNull() ?: defaultPort
        return host to port.coerceIn(1, 65535)
    }
}
