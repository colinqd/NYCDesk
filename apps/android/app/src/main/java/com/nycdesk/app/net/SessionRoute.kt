package com.nycdesk.app.net

/**
 * 会话这条 TCP 到底走了哪条路 —— 界面那一行「链路」的文字。
 *
 * 为什么需要这个类：原来那行是 `if (alpnHit) "已分流" else "未分流（直连信令）"`，而
 * `alpnHit` 读的是**协商回来的 ALPN**。8443 上的 muxd 只窥探 ClientHello 之后原样转发，
 * 被控端服务端**不会回选 ALPN**（项目里没有任何一处回选），所以这条判据在我们这套架构里
 * 恒为 false：用户今天明明走在隧道里（服务器日志 `route=tunnel(alpn)
 * sni="nycdesk-tunnel.local"`），面板却写着"未分流（直连信令）"。用户据此判断"分流失败"，
 * 排查方向从一开始就错了。
 *
 * 现在的口径只陈述**本端确实知道的事实**，不再假装知道对端怎么选的：
 *   - 走了中继授权（前导 + 票据）→ 中继；
 *   - 候选地址是被控端自己的本机地址（`kind=host`，或私有/回环地址）→ 直连，不经服务器；
 *   - 否则本端在 ClientHello 里带了 ALPN/SNI → 已按分流标识发起（对端不回选属设计如此）；
 *   - 本端没带（明文调试路径）→ 未分流。
 *
 * 为什么最后一条保留：它是**真实存在的状态**（`--insecure-plaintext` 联调），
 * 删掉它只会让那种会话被误报成"已分流"。
 */
enum class SessionRouteKind {
    /** 经服务器 8443 的 muxd，本端带了 ALPN/SNI 分流标识。 */
    TUNNEL,

    /** 直连被控端的本机地址，不经过服务器。 */
    DIRECT,

    /** 经中继授权（票据前导）转发字节；与 ALPN 分流无关。 */
    RELAY,

    /** 本端没设 ALPN/SNI（明文调试路径），无从谈分流。 */
    NO_META,
}

object SessionRoute {

    /**
     * 分类。`kind` 是信令 lookup 返回的候选类型（`host` / `srflx` / `relay`，见
     * `protocol/schema/protocol.toml` 的 candidate 定义），空串 = 老被控端没报。
     */
    fun classify(viaRelay: Boolean, candidateKind: String, addr: String, metaSent: Boolean): SessionRouteKind {
        if (viaRelay) return SessionRouteKind.RELAY
        if (candidateKind == "host" || isPrivateAddress(addr)) return SessionRouteKind.DIRECT
        if (metaSent) return SessionRouteKind.TUNNEL
        return SessionRouteKind.NO_META
    }

    /** 面板上直接显示的那一段（不带分隔符，由 [com.nycdesk.app.view.SessionInfoText] 拼）。 */
    fun label(kind: SessionRouteKind): String = when (kind) {
        SessionRouteKind.TUNNEL -> "已分流（本端已发 ALPN/SNI；对端未回选，属设计如此）"
        SessionRouteKind.DIRECT -> "直连（不经服务器）"
        SessionRouteKind.RELAY -> "中继（服务器转发字节；不经 ALPN 分流）"
        SessionRouteKind.NO_META -> "未分流（本端未设 ALPN/SNI）"
    }

    /**
     * 私有 / 回环 / 链路本地地址。候选地址是被控端上报的**它自己的**地址，所以私有地址
     * 就意味着这条连接没有经过服务器（RFC1918 与 IPv6 的 ULA/link-local 都算）。
     *
     * 只认 IP 字面量：主机名（老被控端可能报机器名）不猜——猜错就是把"经服务器"说成"直连"。
     */
    internal fun isPrivateAddress(addr: String): Boolean {
        val text = addr.trim().lowercase()
        if (text.isEmpty()) return false
        if (text == "::1" || text == "localhost") return true
        if (text.startsWith("fe80:") || text.startsWith("fc") || text.startsWith("fd")) {
            // IPv6 link-local 与 ULA。注意 "fc"/"fd" 前缀只对 IPv6 成立，
            // IPv4 的 10.x 走下面的分支，两者不会互相误判。
            if (text.contains(':')) return true
        }
        val parts = text.split('.')
        if (parts.size != 4) return false
        val octets = parts.map { it.toIntOrNull() ?: return false }
        if (octets.any { it < 0 || it > 255 }) return false
        return when {
            octets[0] == 10 -> true
            octets[0] == 127 -> true
            octets[0] == 169 && octets[1] == 254 -> true
            octets[0] == 172 && octets[1] in 16..31 -> true
            octets[0] == 192 && octets[1] == 168 -> true
            else -> false
        }
    }
}
