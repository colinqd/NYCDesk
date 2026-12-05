package com.nycdesk.server.core

/**
 * 手机端服务器的四个端口。
 *
 * 默认值与生产拓扑一致（`docs/ingress.md` §1）：**入口 8443 一个口对外**，信令 9443 与
 * 中继 9444 只在回环上，STUN 3478 走 UDP（alternate 用 3479，由信令自己 +1 绑定）。
 *
 * 为什么做成配置项而不是常量：手机上「8443 已被别的 App 占了」是常态（同一台机器装了
 * 两份 NYCDesk，或者用户自己跑了个 Web 服务）。硬编码的结果是启动失败且没有出路。
 * 但改入口端口的代价要被说清 —— 客户端填的地址、下发给会话两端的中继地址都得跟着换，
 * 所以界面上改完之后必须按新端口重新给客户端配地址。
 */
data class ServerPorts(
    val entry: Int = DEFAULT_ENTRY,
    val signaling: Int = DEFAULT_SIGNALING,
    val relay: Int = DEFAULT_RELAY,
    val stun: Int = DEFAULT_STUN,
) {
    /** STUN 的另一端口：信令按「主端口 +1」绑定，绑不上时客户端会把 NAT 映射行为报成 Unknown。 */
    val stunAlternate: Int get() = stun + ALTERNATE_OFFSET

    /**
     * 配置层面的问题（与「端口此刻是否被占用」无关，那条在 [PortProbe] 里）。
     * 返回空列表表示可以拿去启动。
     */
    fun problems(): List<String> {
        val issues = mutableListOf<String>()
        for ((name, port) in named()) {
            if (port < MIN_PORT || port > MAX_PORT) {
                issues += "$name 端口 $port 不可用：手机端非 root 只能绑 $MIN_PORT..$MAX_PORT 的端口"
            }
        }
        if (issues.isNotEmpty()) {
            return issues
        }
        val ports = named()
        for (i in ports.indices) {
            for (j in i + 1 until ports.size) {
                if (ports[i].second == ports[j].second) {
                    issues += "${ports[i].first}端口与${ports[j].first}端口相同（都是 ${ports[i].second}），两个服务会互相抢绑"
                }
            }
        }
        if (stun + ALTERNATE_OFFSET > MAX_PORT) {
            issues += "STUN 端口 $stun 的备用端口 ${stunAlternate} 越界，请把 STUN 端口调到 $MIN_PORT..${MAX_PORT - ALTERNATE_OFFSET}"
        } else {
            for ((name, port) in listOf("入口" to entry, "信令" to signaling, "中继" to relay)) {
                if (port == stunAlternate) {
                    issues += "STUN 备用端口 $stunAlternate 与${name}端口冲突，请把 STUN 端口换个值"
                }
            }
        }
        return issues
    }

    private fun named(): List<Pair<String, Int>> =
        listOf("入口" to entry, "信令" to signaling, "中继" to relay, "STUN" to stun)

    companion object {
        const val DEFAULT_ENTRY = 8443
        const val DEFAULT_SIGNALING = 9443
        const val DEFAULT_RELAY = 9444
        const val DEFAULT_STUN = 3478

        /** 1024 以下要特权，手机端非 root 绑不上；265535 是端口上界。 */
        const val MIN_PORT = 1024
        const val MAX_PORT = 65535

        /** 与 `server/signaling/internal/stun/server.go` 的 `alternatePortOffset` 必须相同。 */
        const val ALTERNATE_OFFSET = 1

        /**
         * 解析界面上的四个输入框。空串按默认值处理（用户清空一格不等于要关掉服务），
         * 非数字或不合法时返回逐条可照做的错误，而不是抛异常。
         */
        fun parse(entry: String, signaling: String, relay: String, stun: String): Parsed {
            val errors = mutableListOf<String>()
            val ports = ServerPorts(
                entry = parseField("入口", entry, DEFAULT_ENTRY, errors),
                signaling = parseField("信令", signaling, DEFAULT_SIGNALING, errors),
                relay = parseField("中继", relay, DEFAULT_RELAY, errors),
                stun = parseField("STUN", stun, DEFAULT_STUN, errors),
            )
            if (errors.isNotEmpty()) {
                return Parsed.Invalid(errors)
            }
            val problems = ports.problems()
            return if (problems.isEmpty()) Parsed.Ok(ports) else Parsed.Invalid(problems)
        }

        private fun parseField(
            name: String,
            text: String,
            fallback: Int,
            errors: MutableList<String>,
        ): Int {
            val trimmed = text.trim()
            if (trimmed.isEmpty()) {
                return fallback
            }
            val value = trimmed.toIntOrNull()
            if (value == null) {
                errors += "${name}端口必须是数字（现在是「$trimmed」）"
                return fallback
            }
            return value
        }
    }

    sealed class Parsed {
        data class Ok(val ports: ServerPorts) : Parsed()
        data class Invalid(val errors: List<String>) : Parsed()
    }
}
