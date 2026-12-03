package com.nycdesk.app.net

/**
 * 信令服务器的身份从哪来（方案 §P0：`手填 pin > 签名 manifest > TOFU`）。
 *
 * 这条判定单独成对象而不是写在 Activity 里，是因为它决定的是**安全语义**：
 * 判成 Pinned 就严格拒绝，判成 Tofu 就首次接受。UI 层只该搬值，不该做这个判断。
 *
 * 三条规则各自的理由：
 *   1. **手填优先**：用户改 pin 的唯一目的就是覆盖配置（换服务器、轮换中的新 pin、
 *      自建服务器自签证书）。悄悄与配置层合并会让「我明明填了」变成一句空话。
 *   2. **manifest 只对它描述的那台服务器生效**。这是旧实现最贵的一个坑：manifest 是
 *      运维为**生产端点**签的一组 pin，却对任何地址都拿去比 —— 于是自建服务器
 *      （哪怕用户只粘了一串 `码@主机:端口`）必然报 `TLS_PIN_MISMATCH`，
 *      而那句话读起来像「你填错了 pin」，实际上根本没有人为那台服务器填过 pin。
 *   3. **其余一律 TOFU**：没有 pin 不等于"拒绝连接"，等于"第一次见，记下来"。
 */
object ServerIdentity {

    /** Pinned 的来源，只用于日志/界面说明，不参与判定。 */
    enum class Source(val label: String) {
        TYPED("手填 pin"),
        MANIFEST("签名 manifest"),
    }

    sealed class Decision {
        /** 严格校验：[pins] 必须命中。 */
        class Pinned(val pins: List<String>, val source: Source) : Decision() {
            override fun toString(): String = "Pinned(${source.label}, ${pins.size} 条)"
        }

        /** 首次信任：[knownPin] 为空 = 第一次连这台。[knownPin] 由调用方从 TOFU 记录里取。 */
        class Tofu(val knownPin: String?) : Decision() {
            override fun toString(): String = "Tofu(known=${knownPin != null})"
        }
    }

    /**
     * @param targetAddr 这次要连的 `host:port`
     * @param typedPin 用户在「高级」里手填的 pin（**不是**配置层预填进输入框的那个值；
     *   预填值由调用方判定后传 null —— 否则"运维下发了新 pin"会被一个从没被改过的输入框永久压住）
     * @param trustedAddr 签名 manifest / 端点配置描述的那台服务器
     * @param trustedPins 上述来源给的 pin（可能为空 = 没有可信身份）
     * @param knownTofuPin 本机为 [targetAddr] 记下的身份（没有记录则 null）
     *
     * @throws IllegalArgumentException 手填的 pin 不是 64 位 hex（调用方直接把 message 给用户看）
     */
    fun decide(
        targetAddr: String,
        typedPin: String?,
        trustedAddr: String?,
        trustedPins: List<String>,
        knownTofuPin: String?,
    ): Decision {
        val typed = typedPin?.trim().orEmpty()
        if (typed.isNotEmpty()) return Decision.Pinned(listOf(TlsPin.normalizePin(typed)), Source.TYPED)
        if (trustedPins.isNotEmpty() && trustedAddr == targetAddr) {
            return Decision.Pinned(trustedPins.map { TlsPin.normalizePin(it) }, Source.MANIFEST)
        }
        return Decision.Tofu(knownTofuPin?.let { TlsPin.normalizePin(it) })
    }
}
