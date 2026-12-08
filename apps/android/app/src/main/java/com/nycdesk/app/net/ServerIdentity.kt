package com.nycdesk.app.net

/**
 * 信令服务器的身份从哪来（方案 §P0；NYCD-183 起 pin 属于服务器列表的每一条）。
 *
 * 这条判定单独成对象而不是写在 Activity 里，是因为它决定的是**安全语义**：
 * 判成 Pinned 就严格拒绝，判成 Tofu 就首次接受。UI 层只该搬值，不该做这个判断。
 *
 * 三条规则各自的理由：
 *   1. **列表里那一条的 pin 优先**：用户在服务器列表里为一台机器配的 pin 就是他的显式指令
 *      （换服务器、轮换中的新 pin、自建服务器自签证书），必须压过 manifest。
 *      NYCD-183 之前这个值来自「高级」里一个不分地址的输入框，那个框已经删掉。
 *   2. **任何一个身份只对它自己的地址有效**（[Identity.addr]）。这是旧实现最贵的一个坑：
 *      pin 与地址分开流传，于是配置里**任意一台**的 pin 都会拿去校验你**实际要连的**那台，
 *      报出来的却是 `TLS_PIN_MISMATCH` —— 用户看到的是「你配置的 pin 不对」，而他根本没为
 *      这台配过（现场 NYCD-143：配置里只有一台局域网机器的 pin，地址换成域名后必失败）。
 *      地址维度只在这一层挑，因为这是唯一一处"从候选身份里选出本次要用的那条"的地方。
 *   3. **其余一律 TOFU**：没有 pin 不等于"拒绝连接"，等于"第一次见，记下来"。
 */
object ServerIdentity {

    /** 一条「某台服务器的身份」。**pin 是 [addr] 的属性**，不许脱离地址单独流传。 */
    class Identity(val addr: String, val pins: List<String>, val sourceLabel: String)

    /** 判定的来源，只用于日志/界面说明，不参与判定。 */
    enum class Source(val label: String) {
        TYPED("列表里的 pin"),
        MANIFEST("签名 manifest"),
        TOFU("本机记录（TOFU）"),
        FIRST_USE("首次信任（TOFU）"),
    }

    sealed class Decision {
        abstract val source: Source

        /** [from] 是候选身份自带的来源标签（例如「运维下发」），只进日志。 */
        class Pinned(val pins: List<String>, override val source: Source, val from: String) : Decision() {
            /** 带指纹前缀：判定进日志/断言文案时，"用的是哪一条"必须看得见（只放 8 位）。 */
            override fun toString(): String =
                "Pinned(${source.label}，${pins.size} 条，${TofuStore.prefix(pins.first())})"
        }

        /** [knownPin] 为空 = 这台还没见过（首次信任）；非空 = 本机为**这个地址**记下的身份。 */
        class Tofu(val knownPin: String?, val from: String) : Decision() {
            override val source: Source get() = if (knownPin != null) Source.TOFU else Source.FIRST_USE

            override fun toString(): String = "Tofu(known=${knownPin != null})"
        }
    }

    /**
     * @param targetAddr 这次要连的 `host:port`
     * @param typedPin 服务器列表里**这条记录**自带的 pin（`null` = 这台没有配身份）
     * @param trusted 候选身份（每条自带地址；可以是 0 条）
     * @param knownTofuPin 本机为 [targetAddr] 记下的身份（没有记录则 null）
     *
     * @throws IllegalArgumentException 配的 pin 不是 64 位 hex（调用方直接把 message 给用户看）
     */
    fun decide(
        targetAddr: String,
        typedPin: String?,
        trusted: List<Identity>,
        knownTofuPin: String?,
    ): Decision {
        val typed = typedPin?.trim().orEmpty()
        if (typed.isNotEmpty()) return Decision.Pinned(listOf(TlsPin.normalizePin(typed)), Source.TYPED, "服务器列表")

        // 地址维度就是这一行：别的地址的身份不是这台的身份。
        // 没有它，配置里列了任意一台，它的 pin 就会去校验你实际要连的那台（NYCD-143）。
        // 空 pins 的条目不算身份：内置默认的形态是「只有地址、没有身份」，那是 TOFU 的入口。
        val match = trusted.firstOrNull { it.addr == targetAddr && it.pins.isNotEmpty() }
        if (match != null) {
            return Decision.Pinned(match.pins.map { TlsPin.normalizePin(it) }, Source.MANIFEST, match.sourceLabel)
        }
        return Decision.Tofu(knownTofuPin?.let { TlsPin.normalizePin(it) }, "本机记录")
    }

    /**
     * 一行日志：地址、选了哪条来源、（有的话）身份指纹的前 8 位。
     *
     * 为什么要有这行：事后问「这次凭什么信了这台」时，只有它能回答；而完整指纹在
     * `tls.identity_changed` / `tls.pin_mismatch` 两行里对账，这里只放前缀，避免日志变成
     * 一整张身份清单。
     */
    fun describe(addr: String, decision: Decision): String = buildString {
        append("addr=").append(addr)
        append(" source=").append(decision.source.label)
        when (decision) {
            is Decision.Pinned -> {
                if (decision.from.isNotEmpty()) append("(").append(decision.from).append(")")
                append(" fingerprint=").append(TofuStore.prefix(decision.pins.first()))
            }
            is Decision.Tofu -> append(" fingerprint=").append(
                decision.knownPin?.let { TofuStore.prefix(it) } ?: "首次",
            )
        }
    }
}
