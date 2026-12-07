package com.nycdesk.app.net

import java.util.Locale

/**
 * 直连（无信令）时的「被控端在哪」：用户手填的 `主机:端口`。
 *
 * 为什么不能复用 [ConnectCode.parseServer]：那个解析器服务的是**信令服务器**地址，
 * 按「最后一个冒号」切分，于是一个 IPv6 字面量（`[fe80::1]:7812`）会被切成 host=`[fe80::`
 * ——用户看到的是「端口不是数字」，而真正的原因是这台机器根本填不进来。
 * 直连要连的往往是同一台 PC 的链路本地地址，IPv6 不是可选场景。
 *
 * 与 [EndpointConfig] 的关系：主机名 / IPv4 那一段**仍然交给它校验**（一份实现，
 * 不另写一套主机名规则）；IPv6 字面量单独在这里做形状校验 —— 只判「像一个 IPv6 字面量」，
 * 能不能真路由由 socket 决定，这里多说的话就会变成一句猜。
 *
 * 纯 Kotlin（只用 [EndpointConfig]），JVM 单测直接跑。
 */
object DirectAddress {

    /** 输入格式错误：文案直接给用户看，必须说清「应该长什么样」。 */
    class FormatException(message: String) : Exception(message)

    /**
     * 一个被控端地址。
     *
     * [key] 是 TOFU pin 的键：直连身份随地址走，地址写法不同（大小写、IPv6 的压缩形式）
     * 不该各留一份记录。键用**显示形态的小写**，与界面上看到的那串一致。
     */
    data class Target(val host: String, val port: Int) {
        val addr: String get() = if (host.contains(':')) "[$host]:$port" else "$host:$port"
        val key: String get() = addr.lowercase(Locale.US)
    }

    /**
     * 解析 `主机:端口` / `[IPv6]:端口`。
     *
     * 空串是**错误**而不是「用界面上已有的值」：直连没有「当前选中的服务器」可以兜底，
     * 空着就拨不出去。返回 null 会让调用点各自决定「空算不算错」，那必然两处不一致。
     */
    fun parse(raw: String): Target {
        val text = raw.trim()
        if (text.isEmpty()) throw FormatException("请填写被控端地址：主机:端口（例如 192.168.1.10:7812）")
        if (text.contains('@')) {
            throw FormatException("被控端地址里不该有 @：直连时地址与配对码分两个框填")
        }
        if (text.contains("://")) {
            throw FormatException("只填主机与端口，不要带 http:// 之类的协议前缀")
        }
        if (text.startsWith("[")) return parseBracketed(text)
        if (text.count { it == ':' } > 1) {
            throw FormatException("IPv6 地址要写在方括号里：例如 [fe80::1]:7812")
        }
        val colon = text.lastIndexOf(':')
        if (colon <= 0 || colon == text.length - 1) {
            throw FormatException("被控端地址缺少端口：应为 主机:端口（例如 192.168.1.10:7812）")
        }
        val host = text.substring(0, colon).trim()
        val port = parsePort(text.substring(colon + 1))
        return Target(validateHost(host), port)
    }

    /**
     * 界面上「地址」「端口」两个框 → 一个 [Target]。
     *
     * 两个框而不是一个 `host:port`：直连页按 IA 的字段表摆（`docs/ui-ia.md` §3.2），
     * 而用户抄被控端打印的地址时两段是分开念的。合成与校验只在这里做一次 ——
     * 让 Activity 自己拼字符串，IPv6 的方括号必然会有一处漏掉。
     */
    fun combine(hostText: String, portText: String): Target {
        val host = hostText.trim().let {
            if (it.length >= 2 && it.startsWith("[") && it.endsWith("]")) it.substring(1, it.length - 1) else it
        }
        if (host.isEmpty()) throw FormatException("请填写被控端地址：例如 192.168.1.10")
        val port = portText.trim()
        if (port.isEmpty()) throw FormatException("请填写被控端端口：例如 7812")
        return parse(if (host.contains(':')) "[$host]:$port" else "$host:$port")
    }

    /** 给界面的一句话：这个地址该长什么样（与 [parse] 的失败文案同源）。 */
    fun expectedForm(): String =
        "被控端地址应为 主机:端口（例如 192.168.1.10:7812）；IPv6 要写成 [fe80::1]:7812"

    private fun parseBracketed(text: String): Target {
        val close = text.indexOf(']')
        if (close < 0) throw FormatException("IPv6 地址缺少右方括号：应写成 [fe80::1]:7812")
        val host = text.substring(1, close)
        if (host.isEmpty()) throw FormatException("方括号里没有地址：应写成 [fe80::1]:7812")
        if (!looksLikeIpv6(host)) throw FormatException("方括号里的不是 IPv6 字面量：$host")
        val rest = text.substring(close + 1)
        if (!rest.startsWith(':')) {
            throw FormatException("IPv6 地址缺少端口：应写成 [fe80::1]:7812")
        }
        return Target(host, parsePort(rest.substring(1)))
    }

    private fun parsePort(raw: String): Int {
        val value = raw.trim()
        val port = value.toIntOrNull() ?: throw FormatException("端口不是数字：$value")
        if (port !in 1..65535) throw FormatException("端口越界（1..65535）：$port")
        return port
    }

    /** 主机名 / IPv4 交给 [EndpointConfig]（一条规则只有一份），失败翻译成给用户看的句子。 */
    private fun validateHost(host: String): String {
        if (host.isEmpty()) throw FormatException("被控端地址缺少主机：应为 主机:端口")
        try {
            EndpointConfig.validate(EndpointConfig.Endpoint(host, 1))
        } catch (e: EndpointConfig.ConfigException) {
            throw FormatException("被控端地址不合法：${e.message}")
        }
        return host
    }

    /**
     * IPv6 字面量的**形状**校验：冒号分段、只含 hex 与点（内嵌 IPv4）。
     *
     * 不做完整文法（压缩写法的位数、:: 只能出现一次）——判错一次就是「用户的地址明明能用却被
     * 挡在门外」，而真的写错时 socket 会给出准确的 `NoRouteToHost`/解析失败，那句更可信。
     * 这里挡住的是**一眼能看出的错**：把 IPv4 填进方括号、把域名当 IPv6。
     */
    private fun looksLikeIpv6(host: String): Boolean {
        if (host.count { it == ':' } < 2) return false
        if (host.any { it == '%' }) return false
        return host.all { it.isDigit() || it.lowercaseChar() in 'a'..'f' || it == ':' || it == '.' }
    }
}
