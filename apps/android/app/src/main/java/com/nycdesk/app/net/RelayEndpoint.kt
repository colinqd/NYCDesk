package com.nycdesk.app.net

import java.io.IOException

/**
 * 一次中继接入的全部参数（信令 `signaling.relay`(105) 推送里填满的那四个字段）。
 *
 * 为什么要一个独立的类型而不是把四个字段摊在 `SessionClient` 的构造参数里：
 * 中继是**部署形态**，不是会话协议的一部分。摊开以后，凡是碰会话通道的地方都会看到
 * `token` / `role`，而它们对会话 TLS、对帧编解码毫无意义；类型化之后，只有
 * [RelayPrelude] 与判定层认识它们，会话层只拿到"一条已经可以开始 TLS 的流"。
 *
 * 安全边界：`token` 是一次性凭据，**绝不进日志、绝不进界面**。它只活在这个对象里，
 * 用完即随对象一起被丢弃（票据在中继侧也是一次性的）。
 */
data class RelayEndpoint(
    val addr: String,
    val port: Int,
    val token: String,
    val sessionId: String,
    /** 中继按 (session_id, role) 配对；主控端恒为 viewer（角色由服务器按连接身份签发）。 */
    val role: String = RelayPrelude.ROLE_VIEWER,
    /**
     * 授权过期时刻（Unix 毫秒，服务器填）。0 = 服务器没报：按"不判过期"处理，
     * 让中继自己用 `ERR expired` 兜底——比在客户端猜一个 TTL 更诚实。
     */
    val expiresAtMs: Long = 0L,
) {
    /** 本地先判过期：票已经过期时**不拨号**，用户看到的必须是"授权过期"而不是"连不上"。 */
    fun isExpired(nowMs: Long): Boolean = expiresAtMs > 0 && nowMs >= expiresAtMs

    /**
     * 四个字段齐不齐：选路那层要在拨号**之前**判它能不能当中继后备。
     *
     * [requireComplete] 与它同一份判据：分开写两遍，迟早有一边漏掉一个字段。
     */
    val isComplete: Boolean
        get() = addr.isNotBlank() && port in 1..65535 && token.isNotBlank() && sessionId.isNotBlank()

    /**
     * 四个字段缺一个都不许拨：缺 addr/port 不知道拨哪、缺 ticket 进不去、缺 session_id
     * 不知道该跟谁配。缺任何一个都不是"降级使用"的场景，而是版本不匹配（服务端没填满），
     * 与 native 侧 `ApplyRelayGrant` 的判据逐条对齐。
     */
    fun requireComplete() {
        if (isComplete) return
        val missing = when {
            addr.isBlank() -> "addr"
            port !in 1..65535 -> "port"
            token.isBlank() -> "token"
            else -> "session_id"
        }
        throw RelayException.Rejected(
            reason = "grant_incomplete",
            addr = addr,
            port = port,
            hint = "服务器下发的中继授权缺少 $missing（服务端版本不匹配）",
        )
    }
}

/**
 * 中继失败的三类结局。它们是 `protocol/schema/errors.toml` 里 schema_rev 16 的三条错误码
 * （RELAY_GRANT_EXPIRED / RELAY_UNAVAILABLE / RELAY_REJECTED）在 Android 侧的落地。
 *
 * 为什么必须分成三个类型而不是一个带 message 的 IOException：
 *   - **授权过期**与**中继拒票**都不能重试（票据一次性），而**中继不可达**可以换网络重试。
 *     一个笼统的异常会让上层把所有情况都写成"请重试"，用户就会一直重试一张废票；
 *   - 界面文案要指出下一步动作，三种动作完全不同（重新发起连接 / 换网络 / 重新配对）。
 *
 * Android 的协议层是手写的（`Msg.kt` / `Reply` 同一口径，见 boundary 规则里登记的例外），
 * 所以这里的三个字符串常量与 schema 同名同值，并由 JVM 单测钉住字面量。
 */
sealed class RelayException(
    val code: String,
    message: String,
    cause: Throwable? = null,
) : IOException(message, cause) {

    /** 票在本地就已过期，或者中继回 `ERR expired`。必须重新申请授权，重试同一张票无意义。 */
    class GrantExpired(
        val addr: String,
        val port: Int,
    ) : RelayException(
        code = CODE_GRANT_EXPIRED,
        message = "中继授权已过期（$CODE_GRANT_EXPIRED）：$addr:$port 的授权只对一次连接有效，" +
            "请重新发起连接以取得新授权",
    )

    /**
     * 拨号阶段就不通：连接被拒、超时、DNS 失败。链路问题，可换网络后重试。
     *
     * [tried] 非空时是**候选链**全部失败：这时 message 里必须逐个列出地址与失败类型
     * （`tried=[2408:…]:8443(no_route),aisvr.asia:8443(timeout)`）——只说"连不上"
     * 用户无从判断是地址族不对、端口没放行，还是主机名解析不出来。
     */
    class Unavailable(
        val addr: String,
        val port: Int,
        cause: Throwable?,
        val tried: List<RelayTargets.Attempt> = emptyList(),
    ) : RelayException(
        code = CODE_UNAVAILABLE,
        message = if (tried.isEmpty()) {
            "中继暂不可用（$CODE_UNAVAILABLE）：连不上 $addr:$port（${cause?.javaClass?.simpleName ?: "未知原因"}）"
        } else {
            "中继暂不可用（$CODE_UNAVAILABLE）：" + RelayTargets.describe(tried)
        },
        cause = cause,
    )

    /**
     * 中继明确拒绝，或前导阶段判定这张票已经作废（`pair_timeout` 也归这里：对端没出现，
     * 这张票同样已经死掉）。同票重试只会再被拒一次。
     */
    class Rejected(
        val reason: String,
        val addr: String,
        val port: Int,
        val hint: String = hintFor(reason),
    ) : RelayException(
        code = CODE_REJECTED,
        message = "中继拒绝了本次授权（$CODE_REJECTED）：$addr:$port · $hint",
    )

    companion object {
        const val CODE_GRANT_EXPIRED = "RELAY_GRANT_EXPIRED"
        const val CODE_UNAVAILABLE = "RELAY_UNAVAILABLE"
        const val CODE_REJECTED = "RELAY_REJECTED"

        /**
         * 拒绝原因到人话的映射。取值来自中继前导协议的 `ERR <reason>`（见
         * `server/signaling/internal/relay/relay.go` 的 reason* 常量）以及本端在前导阶段
         * 自己判定的三个值（grant_incomplete / pair_timeout / paired_before_ok / eof_before_paired）。
         */
        private fun hintFor(reason: String): String = when (reason) {
            "expired" -> "授权已过期"
            "replay" -> "这张授权已经被用过（票据一次性）"
            "superseded" -> "这张授权已被同一会话的新授权取代"
            "role_taken" -> "该角色已有一个连接占用"
            "bad_token", "session_mismatch", "role_mismatch" -> "授权票据与本次会话不匹配"
            "pair_timeout" -> "对端没有在中继上出现（被控端未上线，或中继配对超时）"
            "paired_before_ok" -> "中继在鉴权确认之前就宣布配对（协议异常）"
            "eof_before_paired" -> "中继在配对完成前关闭了连接"
            "bad_prelude" -> "中继没看懂前导行（协议版本不匹配）"
            else -> "原因：$reason"
        }
    }
}

/**
 * 本次会话走哪条传输：中继还是直连。
 *
 * 这条判据单独成对象是为了能被 JVM 单测直接钉住，而不是埋在 `MainActivity` 的
 * 后台线程里——"没有授权就保持直连"与"授权过期必须报错、不许悄悄退回直连"是两条
 * 方向相反的要求，写在一个 200 行的 `try` 块里没人能证明它对。
 *
 * 判据（顺序固定）：
 *   1. 没有授权（服务器没配中继 / 回了 RELAY_REQUIRED）→ [Decision.Direct]，既有行为不变；
 *   2. 有授权但已过期 → 抛 [RelayException.GrantExpired]（**不**回落直连：
 *      那会让"中继为什么没生效"变成一次静默降级，用户在外面看到的是直连超时）；
 *   3. 有授权且未过期 → [Decision.ViaRelay]。
 */
object RelayPolicy {

    sealed class Decision {
        /** 走中继：会话 TLS 建立在中继前导完成之后的那条流上。 */
        data class ViaRelay(val endpoint: RelayEndpoint) : Decision()

        /** 走直连候选（既有路径，一行未改）。 */
        object Direct : Decision()
    }

    fun decide(grant: RelayEndpoint?, nowMs: Long): Decision {
        if (grant == null) return Decision.Direct
        if (grant.isExpired(nowMs)) throw RelayException.GrantExpired(grant.addr, grant.port)
        grant.requireComplete()
        return Decision.ViaRelay(grant)
    }
}
