package com.nycdesk.app.net

import javax.net.ssl.TrustManager

/**
 * 信令这一跳「凭什么相信对端」的一次判决（方案 §P0「TLS 改 TOFU」）。
 *
 * 三种来源合成一条判定（[ServerIdentity]），这里只负责把它变成 JSSE 用的 TrustManager：
 * 手填 pin / 签名 manifest → 严格校验（[TlsPin.trustManagers]）；
 * 两者都没有 → 首次信任（[TlsPin.tofuTrustManagers]）。
 *
 * 为什么是个类型而不是一个 `pins: List<String>`：空列表在旧实现里是**错误**
 * （"没有身份固定就不该连"），现在它是**一条合法路径**（TOFU）。用同一个参数承载
 * 两种语义，调用点看不出「空」到底是漏填还是选了 TOFU —— 那正是这次要消掉的歧义。
 */
sealed class SignalingTrust {

    /** 严格校验。pins 非空由构造方（[ServerIdentity]）保证。 */
    class Pinned(val pins: List<String>) : SignalingTrust() {
        init {
            require(pins.isNotEmpty()) { "Pinned 至少要有一条 pin：留空请用 Tofu" }
        }

        override fun trustManagers(): Array<TrustManager> = TlsPin.trustManagers(pins)

        override fun toString(): String = "Pinned(${pins.size} 条)"
    }

    /**
     * 首次信任。knownPin 为空 = 这个地址还没见过；非空 = 见过，对不上就走提示+继续。
     *
     * @param onAccept 握手验过之后回调（落盘用）。签名里没有 Android 类型，单测可直接跑。
     */
    class Tofu(
        val addr: String,
        val knownPin: String?,
        private val onAccept: (String) -> Unit,
    ) : SignalingTrust() {

        override fun trustManagers(): Array<TrustManager> = TlsPin.tofuTrustManagers(addr, knownPin, onAccept)

        override fun toString(): String = "Tofu($addr, known=${knownPin != null})"
    }

    abstract fun trustManagers(): Array<TrustManager>
}
