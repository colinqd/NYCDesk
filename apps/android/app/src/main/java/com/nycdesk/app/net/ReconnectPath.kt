package com.nycdesk.app.net

/**
 * 重连时的三态与原因（2026-12-07 现场：用户一换网就废）。
 *
 * 为什么要把这件事做成一行**固定形状**的字：换网之后重连走的是哪条路，决定了用户下一步
 * 该做什么 —— 打洞（UDP 直通，最好）／中继（服务器兜底，慢但能用）／直连（TCP 到候选地址）。
 * 只写"已重连"等于什么都没说；而把 UDP 那行的 `reason=`、中继链的 `tried=` 一起带出来，
 * 用户截图就是一份可处置的现场。
 *
 * 形状：`重连：打洞 reason=…` / `重连：中继 reason=relay=tried=…` / `重连：直连`。
 * 首次连接不显示（attemptIndex = 0），既有面板一行未改。
 */
object ReconnectPath {

    const val PUNCHED = "打洞"
    const val RELAY = "中继"
    const val DIRECT = "直连"

    /** 这次实际走上的三态之一。优先级：打洞 > 中继 > 直连（都是"实际走上的"，不是计划）。 */
    fun kind(udpPunched: Boolean, viaRelay: Boolean): String = when {
        udpPunched -> PUNCHED
        viaRelay -> RELAY
        else -> DIRECT
    }

    /** @param attemptIndex 0 = 首次连接（返回空串，调用方保留原有那行）。 */
    fun line(attemptIndex: Int, kind: String, reason: String?): String {
        if (attemptIndex <= 0) return ""
        val detail = reason?.trim()?.takeIf { it.isNotEmpty() }
        return "重连：$kind" + if (detail == null) "" else " reason=$detail"
    }

    /**
     * 从失败行里取出原因那一段：`path=udp_fallback stage=stun reason=stun_unreachable …`
     * → `stun_unreachable`。取不到就退回整行（宁可长一点，也别把原因丢掉）。
     */
    fun reasonOf(line: String?): String? {
        val text = line?.trim()?.takeIf { it.isNotEmpty() } ?: return null
        val marker = "reason="
        val at = text.indexOf(marker)
        if (at < 0) return text
        val rest = text.substring(at + marker.length)
        val end = rest.indexOf(' ')
        return if (end < 0) rest else rest.substring(0, end)
    }
}
