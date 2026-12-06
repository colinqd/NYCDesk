package com.nycdesk.app.net

/**
 * STUN 目标从哪来（NYCD-158）。
 *
 * 缺省是「信令主机 : 3478」——自建节点的默认形状，普通用户不需要多配一项。
 * 但缺省不能是**唯一**来源：用户那台手机服务器只放行了 TCP 8443、UDP 3478 没开，
 * 而"信令走国内节点、STUN 走另一台能用的机器"是完全合理的组合，也是现在唯一能让用户
 * 自己验证打洞的方式（不必等路由器放行 UDP）。
 *
 * 单独抽成对象而不是在 Activity 里拼字符串：这条判据（配置优先、缺省回落）要能用一条
 * 单测钉住，否则"配置了 STUN 却仍打信令主机"这种错只能靠真机才发现。
 */
object StunTargets {

    /** 自建节点的 STUN 缺省端口（与 native 宿主 `--stun` 的缺省一致）。 */
    const val DEFAULT_PORT = 3478

    /**
     * 已知可用的公网 STUN，作为**最后**的兜底候选。
     *
     * 为什么写死一个地址也算合理：用户那台手机服务器只放行 TCP、UDP 3478 没开，
     * 而他没有办法改 `endpoint.json`（在手机私有目录里，没 root 改不了）—— 对他而言
     * "配置项"等于不存在。这一项让他第一次装上去就能看到打洞到底行不行。
     * 它不通也只是多花 500ms，且失败原因会原样写进面板（不许静默换）。
     */
    val KNOWN_GOOD = PunchAddress("100.27.204.28", 3478)

    /** 候选上限：三个，每个 500ms —— 最坏 1.5s，还在"会话建立还没开始"的预算里。 */
    const val MAX_CANDIDATES = 3

    /**
     * 依次要试的 STUN 目标：**显式配置 → 信令主机:3478 → 已知可用**，去重、截到 [MAX_CANDIDATES]。
     *
     * 为什么要一条链而不是一个值：单值一旦不通，用户看到的只有 `stun_unreachable`，
     * 而他能做的只有"去服务器开端口"。链让"这台节点没开 UDP"不再等于"打洞不可用"。
     * 每一项都是独立的 500ms 预算：失败换下一个，但**换必须留痕**（见 [P2pChannel] 的行）。
     */
    fun candidates(configured: PunchAddress?, signalingHost: String): List<PunchAddress> {
        val ordered = mutableListOf<PunchAddress>()
        configured?.takeIf { it.valid }?.let { ordered += it }
        if (signalingHost.isNotBlank()) ordered += PunchAddress(signalingHost, DEFAULT_PORT)
        ordered += KNOWN_GOOD
        val unique = LinkedHashMap<String, PunchAddress>()
        for (target in ordered) unique.putIfAbsent(target.text(), target)
        return unique.values.take(MAX_CANDIDATES)
    }

    /**
     * 实际要打的目标：配置里有就用它，否则信令主机 + [DEFAULT_PORT]。
     *
     * 配置里那条无效（端口越界/主机为空）也回落缺省 —— 解析层已经在报错了，
     * 这里再抛一次只会让"连不上"变成"配置异常"，反而更难判断。
     */
    fun resolve(configured: PunchAddress?, signalingHost: String): PunchAddress =
        configured?.takeIf { it.valid } ?: PunchAddress(signalingHost, DEFAULT_PORT)

    /**
     * 面板上"这条会话打算用哪些 STUN"的一段（会话建立之前的静态描述）。
     *
     * 会话建起来之后面板会换成 [P2pChannel] 那一行（带 fallback#N 与实际用的目标），
     * 这一段只在"还没连上"时有用 —— 但它能让用户提前看出候选顺序对不对。
     */
    fun describeFallback(candidates: List<PunchAddress>, signalingHost: String): String =
        if (candidates.isEmpty()) {
            "stun=none"
        } else {
            "stun=" + candidates.joinToString(" → ") { target ->
                target.text() + if (target.host == signalingHost) "(default)" else "(config)"
            }
        }

    /**
     * 面板/日志里的那一小段：`stun=1.2.3.4:3478`，并说明它是配置来的还是缺省来的。
     *
     * 为什么要标出来源：用户改了配置却没生效（比如改的是另一个 endpoint 条目）时，
     * 这一行是唯一的证据 —— 否则他只能猜"到底打的是哪个 STUN"。
     */
    fun describe(target: PunchAddress, signalingHost: String): String =
        "stun=${target.text()}" + if (target.host == signalingHost) "(default)" else "(config)"
}
