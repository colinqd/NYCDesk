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
     * 实际要打的目标：配置里有就用它，否则信令主机 + [DEFAULT_PORT]。
     *
     * 配置里那条无效（端口越界/主机为空）也回落缺省 —— 解析层已经在报错了，
     * 这里再抛一次只会让"连不上"变成"配置异常"，反而更难判断。
     */
    fun resolve(configured: PunchAddress?, signalingHost: String): PunchAddress =
        configured?.takeIf { it.valid } ?: PunchAddress(signalingHost, DEFAULT_PORT)

    /**
     * 面板/日志里的那一小段：`stun=1.2.3.4:3478`，并说明它是配置来的还是缺省来的。
     *
     * 为什么要标出来源：用户改了配置却没生效（比如改的是另一个 endpoint 条目）时，
     * 这一行是唯一的证据 —— 否则他只能猜"到底打的是哪个 STUN"。
     */
    fun describe(target: PunchAddress, signalingHost: String): String =
        "stun=${target.text()}" + if (target.host == signalingHost) "(default)" else "(config)"
}
